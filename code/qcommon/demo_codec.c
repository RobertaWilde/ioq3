#include "demo_codec.h"

#include <stdarg.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEMO_CODEC_ERROR_SIZE 160
#define DEMO_CODEC_LZ_MIN_MATCH 4u
#define DEMO_CODEC_LZ_HASH_BITS 16u
#define DEMO_CODEC_LZ_HASH_SIZE (1u << DEMO_CODEC_LZ_HASH_BITS)
#define DEMO_CODEC_FRAME_STORED 0x2u

#if defined(__GNUC__) || defined(__clang__)
#define DEMO_CODEC_PRINTF_LIKE(format_index, argument_index) \
	__attribute__((format(printf, format_index, argument_index)))
#else
#define DEMO_CODEC_PRINTF_LIKE(format_index, argument_index)
#endif

struct demo_codec_writer_s {
	demo_io_t io;
	uint32_t block_size;
	int compression_level;
	unsigned char *plain;
	size_t pending;
	unsigned char *compressed;
	size_t compressed_capacity;
	demo_codec_stats_t stats;
	int failed;
	char error[DEMO_CODEC_ERROR_SIZE];
};

struct demo_codec_reader_s {
	demo_io_t io;
	int is_compressed;
	int has_error;
	char error[DEMO_CODEC_ERROR_SIZE];

	unsigned char prefix[DEMO_CODEC_MAGIC_SIZE];
	int prefix_length;
	int prefix_position;

	uint32_t block_size;
	unsigned char *plain;
	size_t plain_capacity;
	uint32_t plain_length;
	uint32_t plain_position;
	unsigned char *compressed;
	size_t compressed_capacity;
	int last_frame;
	int eof;

	demo_codec_stats_t stats;
};

static uint32_t DemoCodec_LoadLe32(const unsigned char *value) {
	return (uint32_t)value[0]
		| ((uint32_t)value[1] << 8)
		| ((uint32_t)value[2] << 16)
		| ((uint32_t)value[3] << 24);
}

static void DemoCodec_StoreLe32(unsigned char *value, uint32_t number) {
	value[0] = (unsigned char)(number & 0xffu);
	value[1] = (unsigned char)((number >> 8) & 0xffu);
	value[2] = (unsigned char)((number >> 16) & 0xffu);
	value[3] = (unsigned char)((number >> 24) & 0xffu);
}

static uint32_t DemoCodec_Crc32(uint32_t initial,
	const unsigned char *data, size_t length) {
	static uint32_t table[256];
	static int table_initialized = 0;
	uint32_t crc = initial ^ 0xffffffffu;
	size_t index;
	unsigned int bit;

	if (!table_initialized) {
		for (index = 0; index < 256; index++) {
			uint32_t entry = (uint32_t)index;
			for (bit = 0; bit < 8; bit++) {
				entry = (entry & 1u)
					? 0xedb88320u ^ (entry >> 1)
					: entry >> 1;
			}
			table[index] = entry;
		}
		table_initialized = 1;
	}

	for (index = 0; index < length; index++) {
		crc = table[(crc ^ data[index]) & 0xffu] ^ (crc >> 8);
	}
	return crc ^ 0xffffffffu;
}

DEMO_CODEC_PRINTF_LIKE(2, 3)
static void DemoCodec_WriterSetError(demo_codec_writer_t *writer,
	const char *format, ...) {
	va_list arguments;

	writer->failed = 1;
	va_start(arguments, format);
	vsnprintf(writer->error, sizeof(writer->error), format, arguments);
	va_end(arguments);
}

DEMO_CODEC_PRINTF_LIKE(2, 3)
static void DemoCodec_ReaderSetError(demo_codec_reader_t *reader,
	const char *format, ...) {
	va_list arguments;

	reader->has_error = 1;
	va_start(arguments, format);
	vsnprintf(reader->error, sizeof(reader->error), format, arguments);
	va_end(arguments);
}

static int DemoCodec_WriterWriteAll(demo_codec_writer_t *writer,
	const void *buffer, size_t length) {
	const unsigned char *pointer = (const unsigned char *)buffer;
	size_t offset = 0;

	while (offset < length) {
		int chunk;
		int written;

		chunk = length - offset > (size_t)INT_MAX
			? INT_MAX : (int)(length - offset);
		written = writer->io.write(pointer + offset, chunk,
			writer->io.user_data);
		if (written < 0) {
			DemoCodec_WriterSetError(writer, "demo output write failed");
			return -1;
		}
		if (written == 0 || written > chunk) {
			DemoCodec_WriterSetError(writer, "short or invalid demo output write");
			return -1;
		}

		offset += (size_t)written;
		writer->stats.container_bytes += (uint64_t)written;
	}

	return 0;
}

static uint32_t DemoCodec_LzHash(const unsigned char *pointer,
	unsigned hash_bits) {
	uint32_t value = (uint32_t)pointer[0]
		| ((uint32_t)pointer[1] << 8)
		| ((uint32_t)pointer[2] << 16);
	return (value * 0x9e3779b9u) >> (32u - hash_bits);
}

static int DemoCodec_LzWriteExtension(unsigned char **cursor,
	const unsigned char *end, size_t value) {
	while (value >= 255u) {
		if (*cursor >= end) {
			return -1;
		}
		**cursor = 255;
		(*cursor)++;
		value -= 255u;
	}
	if (*cursor >= end) {
		return -1;
	}
	**cursor = (unsigned char)value;
	(*cursor)++;
	return 0;
}

static int DemoCodec_LzReadExtension(const unsigned char **cursor,
	const unsigned char *end, size_t *value) {
	size_t result = 0;
	unsigned char byte;

	do {
		if (*cursor >= end) {
			return -1;
		}
		byte = **cursor;
		(*cursor)++;
		result += byte;
	} while (byte == 255);

	*value = result;
	return 0;
}

static size_t DemoCodec_CompressBlock(const unsigned char *input,
	size_t length, int compression_level, unsigned char *output,
	size_t output_capacity) {
	unsigned char *cursor = output;
	unsigned char *end = output + output_capacity;
	uint32_t hash_table[DEMO_CODEC_LZ_HASH_SIZE];
	unsigned hash_bits;
	size_t literal_start = 0;
	size_t position = 0;

	if (compression_level == 0) {
		if (length > output_capacity) {
			return (size_t)-1;
		}
		memcpy(output, input, length);
		return length;
	}

	memset(hash_table, 0xff, sizeof(hash_table));
	if (compression_level <= 3) {
		hash_bits = 12;
	} else if (compression_level <= 6) {
		hash_bits = 14;
	} else {
		hash_bits = DEMO_CODEC_LZ_HASH_BITS;
	}

	while (position < length) {
		size_t candidate = 0;
		size_t match_length = 0;
		size_t literal_length;
		unsigned literal_code;
		size_t match_short;
		unsigned match_code;
		uint32_t hash;
		uint32_t previous;
		uint32_t offset;

		if (position + DEMO_CODEC_LZ_MIN_MATCH <= length) {
			hash = DemoCodec_LzHash(input + position, hash_bits);
			previous = hash_table[hash];
			hash_table[hash] = (uint32_t)position;
			if (previous != UINT32_MAX && previous < position &&
				position - previous <= 0xffffffu) {
				size_t maximum = length - position;

				candidate = previous;
				while (match_length < maximum &&
					input[candidate + match_length] ==
						input[position + match_length]) {
					match_length++;
				}
				if (match_length < DEMO_CODEC_LZ_MIN_MATCH) {
					match_length = 0;
				}
			}
		}

		if (match_length == 0) {
			position++;
			continue;
		}

		literal_length = position - literal_start;
		literal_code = literal_length < 15u
			? (unsigned)literal_length : 15u;
		match_short = match_length - DEMO_CODEC_LZ_MIN_MATCH;
		match_code = match_short < 15u ? (unsigned)match_short : 15u;

		if (cursor + 1 > end) {
			return (size_t)-1;
		}
		*cursor++ = (unsigned char)((literal_code << 4) | match_code);
		if (literal_code == 15u &&
			DemoCodec_LzWriteExtension(&cursor, end, literal_length - 15u) != 0) {
			return (size_t)-1;
		}
		if (cursor + literal_length > end) {
			return (size_t)-1;
		}
		memcpy(cursor, input + literal_start, literal_length);
		cursor += literal_length;

		offset = (uint32_t)(position - candidate);
		if (cursor + 3 > end) {
			return (size_t)-1;
		}
		*cursor++ = (unsigned char)(offset & 0xffu);
		*cursor++ = (unsigned char)((offset >> 8) & 0xffu);
		*cursor++ = (unsigned char)((offset >> 16) & 0xffu);
		if (match_code == 15u &&
			DemoCodec_LzWriteExtension(&cursor, end, match_short - 15u) != 0) {
			return (size_t)-1;
		}

		position += match_length;
		literal_start = position;
	}

	if (literal_start < length) {
		size_t final_literal_length = length - literal_start;
		unsigned final_literal_code =
			final_literal_length < 15u ? (unsigned)final_literal_length : 15u;

		if (cursor + 1 > end) {
			return (size_t)-1;
		}
		*cursor++ = (unsigned char)(final_literal_code << 4);
		if (final_literal_code == 15u &&
			DemoCodec_LzWriteExtension(&cursor, end,
				final_literal_length - 15u) != 0) {
			return (size_t)-1;
		}
		if (cursor + final_literal_length > end) {
			return (size_t)-1;
		}
		memcpy(cursor, input + literal_start, final_literal_length);
		cursor += final_literal_length;
	}

	return (size_t)(cursor - output);
}

static int DemoCodec_DecompressBlock(const unsigned char *input,
	size_t input_length, unsigned char *output, size_t output_capacity,
	size_t expected_length) {
	const unsigned char *cursor = input;
	const unsigned char *input_end = input + input_length;
	unsigned char *output_cursor = output;
	unsigned char *output_end = output + output_capacity;

	if (expected_length > output_capacity) {
		return -1;
	}

	while ((size_t)(output_cursor - output) < expected_length) {
		unsigned token;
		unsigned literal_code;
		unsigned match_code;
		size_t literal_length;
		size_t match_length;
		size_t extension;
		uint32_t offset;
		size_t index;

		if (cursor >= input_end) {
			return -1;
		}
		token = *cursor++;
		literal_code = token >> 4;
		match_code = token & 0x0fu;
		literal_length = literal_code;

		if (literal_code == 15u) {
			if (DemoCodec_LzReadExtension(&cursor, input_end, &extension) != 0) {
				return -1;
			}
			literal_length = 15u + extension;
		}
		if (literal_length > (size_t)(output_end - output_cursor) ||
			cursor + literal_length > input_end) {
			return -1;
		}
		memcpy(output_cursor, cursor, literal_length);
		cursor += literal_length;
		output_cursor += literal_length;

		if (cursor == input_end) {
			break;
		}
		if (cursor + 3 > input_end) {
			return -1;
		}
		offset = (uint32_t)cursor[0]
			| ((uint32_t)cursor[1] << 8)
			| ((uint32_t)cursor[2] << 16);
		cursor += 3;

		match_length = DEMO_CODEC_LZ_MIN_MATCH + match_code;
		if (match_code == 15u) {
			if (DemoCodec_LzReadExtension(&cursor, input_end, &extension) != 0) {
				return -1;
			}
			match_length = DEMO_CODEC_LZ_MIN_MATCH + 15u + extension;
		}
		if (offset == 0 || offset > (size_t)(output_cursor - output) ||
			match_length > (size_t)(output_end - output_cursor)) {
			return -1;
		}

		if (offset >= match_length) {
			memcpy(output_cursor, output_cursor - offset, match_length);
		} else {
			for (index = 0; index < match_length; index++) {
				output_cursor[index] =
					output_cursor[- (ptrdiff_t)offset + (ptrdiff_t)index];
			}
		}
		output_cursor += match_length;
	}

	return (size_t)(output_cursor - output) == expected_length &&
		cursor == input_end ? 0 : -1;
}

static int DemoCodec_WriterEmitFrame(demo_codec_writer_t *writer, int last) {
	unsigned char frame[DEMO_CODEC_FRAME_HEADER_SIZE];
	size_t compressed_length = 0;
	uint32_t flags = last ? DEMO_CODEC_FRAME_LAST : 0u;
	uint32_t checksum = 0;

	if (writer->pending > 0) {
		compressed_length = DemoCodec_CompressBlock(writer->plain,
			writer->pending, writer->compression_level,
			writer->compressed, writer->compressed_capacity);
		if (compressed_length == (size_t)-1) {
			DemoCodec_WriterSetError(writer, "demo block compression failed");
			return -1;
		}
		checksum = DemoCodec_Crc32(0, writer->plain, writer->pending);
		if (writer->compression_level == 0) {
			flags |= DEMO_CODEC_FRAME_STORED;
		}
	} else if (writer->compression_level == 0) {
		flags |= DEMO_CODEC_FRAME_STORED;
	}

	memcpy(frame, "DMB1", 4);
	DemoCodec_StoreLe32(frame + 4, (uint32_t)compressed_length);
	DemoCodec_StoreLe32(frame + 8, (uint32_t)writer->pending);
	DemoCodec_StoreLe32(frame + 12, flags);
	DemoCodec_StoreLe32(frame + 16, checksum);

	if (DemoCodec_WriterWriteAll(writer, frame, sizeof(frame)) != 0) {
		return -1;
	}
	if (compressed_length != 0 &&
		DemoCodec_WriterWriteAll(writer, writer->compressed,
			compressed_length) != 0) {
		return -1;
	}

	writer->stats.block_count++;
	writer->pending = 0;
	return 0;
}

demo_codec_writer_t *DemoCodec_WriterOpen(const demo_io_t *io,
	uint32_t block_size, int compression_level) {
	demo_codec_writer_t *writer;
	unsigned char header[DEMO_CODEC_HEADER_SIZE];

	if (io == NULL || io->write == NULL ||
		block_size < DEMO_CODEC_MIN_BLOCK_SIZE ||
		block_size > DEMO_CODEC_MAX_BLOCK_SIZE ||
		compression_level < 0 || compression_level > 9) {
		return NULL;
	}

	writer = (demo_codec_writer_t *)calloc(1, sizeof(*writer));
	if (writer == NULL) {
		return NULL;
	}

	writer->io = *io;
	writer->block_size = block_size;
	writer->compression_level = compression_level;
	writer->compressed_capacity = (size_t)block_size * 2u + 1024u;
	writer->plain = (unsigned char *)malloc(block_size);
	writer->compressed = (unsigned char *)malloc(writer->compressed_capacity);
	if (writer->plain == NULL || writer->compressed == NULL) {
		DemoCodec_WriterFree(writer);
		return NULL;
	}

	memcpy(header, DEMO_CODEC_MAGIC, DEMO_CODEC_MAGIC_SIZE);
	DemoCodec_StoreLe32(header + 8, DEMO_CODEC_VERSION);
	DemoCodec_StoreLe32(header + 12, DEMO_CODEC_HEADER_SIZE);
	DemoCodec_StoreLe32(header + 16, block_size);
	DemoCodec_StoreLe32(header + 20, 0);

	if (DemoCodec_WriterWriteAll(writer, header, sizeof(header)) != 0) {
		DemoCodec_WriterFree(writer);
		return NULL;
	}

	return writer;
}

int DemoCodec_WriterWrite(demo_codec_writer_t *writer,
	const void *data, size_t length) {
	const unsigned char *pointer = (const unsigned char *)data;

	if (writer == NULL || writer->failed || (data == NULL && length != 0)) {
		return -1;
	}
	if (length == 0) {
		return 0;
	}

	writer->stats.plain_bytes += length;

	while (length > 0) {
		size_t available = (size_t)writer->block_size - writer->pending;
		size_t chunk = length < available ? length : available;

		memcpy(writer->plain + writer->pending, pointer, chunk);
		writer->pending += chunk;
		pointer += chunk;
		length -= chunk;

		if (writer->pending == writer->block_size &&
			DemoCodec_WriterEmitFrame(writer, 0) != 0) {
			return -1;
		}
	}

	return 0;
}

int DemoCodec_WriterClose(demo_codec_writer_t *writer) {
	int result = 0;

	if (writer == NULL) {
		return -1;
	}

	if (!writer->failed && DemoCodec_WriterEmitFrame(writer, 1) != 0) {
		result = -1;
	} else if (writer->failed) {
		result = -1;
	}

	DemoCodec_WriterFree(writer);
	return result;
}

void DemoCodec_WriterFree(demo_codec_writer_t *writer) {
	if (writer == NULL) {
		return;
	}
	free(writer->plain);
	free(writer->compressed);
	free(writer);
}

void DemoCodec_WriterStats(const demo_codec_writer_t *writer,
	demo_codec_stats_t *stats) {
	if (writer == NULL || stats == NULL) {
		return;
	}
	*stats = writer->stats;
}

static int DemoCodec_ReaderReadIo(demo_codec_reader_t *reader,
	void *buffer, int size) {
	int read_count;

	if (reader->io.read == NULL || size <= 0) {
		DemoCodec_ReaderSetError(reader, "invalid demo input");
		return -1;
	}

	read_count = reader->io.read(buffer, size, reader->io.user_data);
	if (read_count < 0) {
		DemoCodec_ReaderSetError(reader, "demo input read failed");
		return -1;
	}
	if (read_count > size) {
		DemoCodec_ReaderSetError(reader, "invalid demo input read result");
		return -1;
	}

	reader->stats.container_bytes += (uint64_t)read_count;
	return read_count;
}

static int DemoCodec_ReaderReadExact(demo_codec_reader_t *reader,
	void *buffer, size_t length) {
	unsigned char *pointer = (unsigned char *)buffer;
	size_t offset = 0;

	while (offset < length) {
		int chunk;
		int read_count;

		chunk = length - offset > (size_t)INT_MAX
			? INT_MAX : (int)(length - offset);
		read_count = DemoCodec_ReaderReadIo(reader, pointer + offset, chunk);
		if (read_count < 0) {
			return -1;
		}
		if (read_count == 0) {
			break;
		}
		offset += (size_t)read_count;
	}

	return (int)offset;
}

static int DemoCodec_ReaderLoadBlock(demo_codec_reader_t *reader) {
	unsigned char frame[DEMO_CODEC_FRAME_HEADER_SIZE];
	uint32_t compressed_size;
	uint32_t plain_size;
	uint32_t flags;
	uint32_t expected_checksum;
	uint32_t actual_checksum;
	int read_count;

	read_count = DemoCodec_ReaderReadExact(reader, frame, sizeof(frame));
	if (read_count != (int)sizeof(frame)) {
		DemoCodec_ReaderSetError(reader, "truncated demo block header");
		return -1;
	}
	if (memcmp(frame, "DMB1", 4) != 0) {
		DemoCodec_ReaderSetError(reader, "bad demo block marker");
		return -1;
	}

	compressed_size = DemoCodec_LoadLe32(frame + 4);
	plain_size = DemoCodec_LoadLe32(frame + 8);
	flags = DemoCodec_LoadLe32(frame + 12);
	expected_checksum = DemoCodec_LoadLe32(frame + 16);

	if ((flags & ~(uint32_t)(DEMO_CODEC_FRAME_LAST |
		DEMO_CODEC_FRAME_STORED)) != 0 ||
		plain_size > (uint32_t)reader->plain_capacity ||
		compressed_size > (uint32_t)reader->compressed_capacity) {
		DemoCodec_ReaderSetError(reader, "invalid demo block header");
		return -1;
	}

	reader->plain_length = 0;
	reader->plain_position = 0;
	reader->last_frame = (flags & DEMO_CODEC_FRAME_LAST) != 0;
	reader->stats.block_count++;

	if (plain_size == 0) {
		if (compressed_size != 0) {
			DemoCodec_ReaderSetError(reader, "empty demo block has data");
			return -1;
		}
		return 0;
	}
	if (compressed_size == 0) {
		DemoCodec_ReaderSetError(reader, "missing demo block data");
		return -1;
	}

	read_count = DemoCodec_ReaderReadExact(reader, reader->compressed,
		compressed_size);
	if (read_count != (int)compressed_size) {
		DemoCodec_ReaderSetError(reader, "truncated demo block data");
		return -1;
	}

	if ((flags & DEMO_CODEC_FRAME_STORED) != 0) {
		if (compressed_size != plain_size) {
			DemoCodec_ReaderSetError(reader, "stored demo block length mismatch");
			return -1;
		}
		memcpy(reader->plain, reader->compressed, plain_size);
	} else if (DemoCodec_DecompressBlock(reader->compressed,
		compressed_size, reader->plain, reader->plain_capacity,
		plain_size) != 0) {
		DemoCodec_ReaderSetError(reader, "demo block decompression failed");
		return -1;
	}

	actual_checksum = DemoCodec_Crc32(0, reader->plain, plain_size);
	if (actual_checksum != expected_checksum) {
		reader->stats.crc_errors++;
		DemoCodec_ReaderSetError(reader, "demo block checksum mismatch");
		return -1;
	}

	reader->plain_length = plain_size;
	return 0;
}

demo_codec_reader_t *DemoCodec_ReaderOpen(const demo_io_t *io) {
	demo_codec_reader_t *reader;
	unsigned char magic[DEMO_CODEC_MAGIC_SIZE];
	unsigned char header[16];
	int read_count;
	uint32_t version;
	uint32_t header_size;
	uint32_t block_size;
	uint32_t flags;

	if (io == NULL || io->read == NULL) {
		return NULL;
	}

	reader = (demo_codec_reader_t *)calloc(1, sizeof(*reader));
	if (reader == NULL) {
		return NULL;
	}
	reader->io = *io;

	read_count = DemoCodec_ReaderReadExact(reader, magic, sizeof(magic));
	if (read_count < 0) {
		return reader;
	}
	if (read_count != (int)sizeof(magic) ||
		memcmp(magic, DEMO_CODEC_MAGIC, DEMO_CODEC_MAGIC_SIZE) != 0) {
		reader->is_compressed = 0;
		memcpy(reader->prefix, magic, (size_t)read_count);
		reader->prefix_length = read_count;
		return reader;
	}

	read_count = DemoCodec_ReaderReadExact(reader, header, sizeof(header));
	if (read_count != (int)sizeof(header)) {
		DemoCodec_ReaderSetError(reader, "truncated demo codec header");
		return reader;
	}

	version = DemoCodec_LoadLe32(header);
	header_size = DemoCodec_LoadLe32(header + 4);
	block_size = DemoCodec_LoadLe32(header + 8);
	flags = DemoCodec_LoadLe32(header + 12);

	if (version != DEMO_CODEC_VERSION ||
		header_size != DEMO_CODEC_HEADER_SIZE ||
		block_size < DEMO_CODEC_MIN_BLOCK_SIZE ||
		block_size > DEMO_CODEC_MAX_BLOCK_SIZE || flags != 0) {
		DemoCodec_ReaderSetError(reader, "unsupported demo codec header");
		return reader;
	}

	reader->is_compressed = 1;
	reader->block_size = block_size;
	reader->plain_capacity = block_size;
	reader->compressed_capacity = (size_t)block_size * 2u + 1024u;
	reader->plain = (unsigned char *)malloc(block_size);
	reader->compressed = (unsigned char *)malloc(reader->compressed_capacity);
	if (reader->plain == NULL || reader->compressed == NULL) {
		DemoCodec_ReaderSetError(reader, "out of demo codec memory");
	}

	return reader;
}

int DemoCodec_ReaderRead(demo_codec_reader_t *reader,
	void *buffer, size_t length) {
	unsigned char *output = (unsigned char *)buffer;
	size_t total = 0;

	if (reader == NULL || buffer == NULL || reader->has_error) {
		return -1;
	}
	if (length == 0) {
		return 0;
	}

	if (!reader->is_compressed) {
		if (reader->prefix_position < reader->prefix_length) {
			size_t available = (size_t)(reader->prefix_length -
				reader->prefix_position);
			size_t chunk = length < available ? length : available;

			memcpy(output, reader->prefix + reader->prefix_position, chunk);
			reader->prefix_position += (int)chunk;
			total += chunk;
		}

		while (total < length) {
			int chunk;
			int read_count;

			chunk = length - total > (size_t)INT_MAX
				? INT_MAX : (int)(length - total);
			read_count = DemoCodec_ReaderReadIo(reader, output + total, chunk);
			if (read_count < 0) {
				return -1;
			}
			if (read_count == 0) {
				break;
			}
			total += (size_t)read_count;
		}

		reader->stats.plain_bytes += total;
		return (int)total;
	}

	while (total < length) {
		if (reader->plain_position < reader->plain_length) {
			size_t available = (size_t)(reader->plain_length -
				reader->plain_position);
			size_t chunk = length - total < available
				? length - total : available;

			memcpy(output + total, reader->plain + reader->plain_position, chunk);
			reader->plain_position += (uint32_t)chunk;
			total += chunk;
			continue;
		}

		if (reader->eof || reader->last_frame) {
			reader->eof = 1;
			break;
		}

		if (DemoCodec_ReaderLoadBlock(reader) != 0) {
			return -1;
		}
	}

	reader->stats.plain_bytes += total;
	return (int)total;
}

void DemoCodec_ReaderClose(demo_codec_reader_t *reader) {
	if (reader == NULL) {
		return;
	}
	free(reader->plain);
	free(reader->compressed);
	free(reader);
}

int DemoCodec_ReaderIsCompressed(const demo_codec_reader_t *reader) {
	return reader != NULL && reader->is_compressed;
}

const char *DemoCodec_ReaderError(const demo_codec_reader_t *reader) {
	if (reader == NULL || !reader->has_error) {
		return NULL;
	}
	return reader->error;
}

void DemoCodec_ReaderStats(const demo_codec_reader_t *reader,
	demo_codec_stats_t *stats) {
	if (reader == NULL || stats == NULL) {
		return;
	}
	*stats = reader->stats;
}
