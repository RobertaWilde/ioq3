#include "../qcommon/demo_codec.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct memory_stream_s {
	unsigned char *data;
	size_t size;
	size_t capacity;
	size_t position;
} memory_stream_t;

static int MemoryStreamRead(void *buffer, int size, void *user_data) {
	memory_stream_t *stream = (memory_stream_t *)user_data;
	size_t available;
	size_t count;

	if (size < 0 || stream == NULL) {
		return -1;
	}
	available = stream->size - stream->position;
	count = (size_t)size < available ? (size_t)size : available;
	memcpy(buffer, stream->data + stream->position, count);
	stream->position += count;
	return (int)count;
}

static int MemoryStreamWrite(const void *buffer, int size, void *user_data) {
	memory_stream_t *stream = (memory_stream_t *)user_data;
	size_t required;
	size_t new_capacity;
	unsigned char *new_data;

	if (size < 0 || stream == NULL) {
		return -1;
	}
	required = stream->size + (size_t)size;
	if (required > stream->capacity) {
		new_capacity = stream->capacity ? stream->capacity : 4096;
		while (new_capacity < required) {
			new_capacity *= 2;
		}
		new_data = (unsigned char *)realloc(stream->data, new_capacity);
		if (new_data == NULL) {
			return -1;
		}
		stream->data = new_data;
		stream->capacity = new_capacity;
	}
	memcpy(stream->data + stream->size, buffer, (size_t)size);
	stream->size = required;
	return size;
}

static void MemoryStreamReset(memory_stream_t *stream) {
	free(stream->data);
	memset(stream, 0, sizeof(*stream));
}

static int ReadAll(demo_codec_reader_t *reader, unsigned char *output,
	size_t length) {
	size_t offset = 0;

	while (offset < length) {
		int count = DemoCodec_ReaderRead(reader, output + offset,
			length - offset);
		if (count < 0) {
			return -1;
		}
		if (count == 0) {
			break;
		}
		offset += (size_t)count;
	}
	return offset == length ? 0 : -1;
}

static int RoundTripBuffer(const unsigned char *input, size_t length,
	uint32_t block_size, int level, memory_stream_t *packed) {
	demo_io_t writer_io;
	demo_codec_writer_t *writer;
	demo_io_t reader_io;
	memory_stream_t input_stream;
	demo_codec_reader_t *reader;
	unsigned char *decoded;
	int result = 0;
	size_t offset = 0;

	memset(&writer_io, 0, sizeof(writer_io));
	writer_io.write = MemoryStreamWrite;
	writer_io.user_data = packed;
	writer = DemoCodec_WriterOpen(&writer_io, block_size, level);
	if (writer == NULL) {
		return -1;
	}

	while (offset < length) {
		size_t chunk = (offset + 37u < length) ? 37u : length - offset;
		if (DemoCodec_WriterWrite(writer, input + offset, chunk) != 0) {
			DemoCodec_WriterClose(writer);
			return -1;
		}
		offset += chunk;
	}
	if (DemoCodec_WriterClose(writer) != 0) {
		return -1;
	}

	memset(&input_stream, 0, sizeof(input_stream));
	input_stream.data = packed->data;
	input_stream.size = packed->size;
	memset(&reader_io, 0, sizeof(reader_io));
	reader_io.read = MemoryStreamRead;
	reader_io.user_data = &input_stream;
	reader = DemoCodec_ReaderOpen(&reader_io);
	if (reader == NULL || !DemoCodec_ReaderIsCompressed(reader) ||
		DemoCodec_ReaderError(reader) != NULL) {
		if (reader != NULL) {
			printf("reader error: %s\n", DemoCodec_ReaderError(reader));
			DemoCodec_ReaderClose(reader);
		}
		return -1;
	}

	decoded = (unsigned char *)malloc(length ? length : 1);
	if (decoded == NULL) {
		DemoCodec_ReaderClose(reader);
		return -1;
	}
	if (ReadAll(reader, decoded, length) != 0 ||
		memcmp(decoded, input, length) != 0) {
		result = -1;
	}
	free(decoded);
	DemoCodec_ReaderClose(reader);
	return result;
}

static unsigned char *MakeDemoLikeStream(size_t *length_out) {
	const size_t record_count = 2048;
	const size_t payload_size = 1024;
	const size_t record_size = 8 + payload_size;
	unsigned char *buffer = (unsigned char *)malloc(record_count * record_size);
	size_t record;
	size_t byte;

	if (buffer == NULL) {
		return NULL;
	}
	for (record = 0; record < record_count; record++) {
		unsigned char *record_pointer = buffer + record * record_size;
		uint32_t sequence = (uint32_t)(record + 1u);
		uint32_t length = (uint32_t)payload_size;

		record_pointer[0] = (unsigned char)(sequence & 0xffu);
		record_pointer[1] = (unsigned char)((sequence >> 8) & 0xffu);
		record_pointer[2] = (unsigned char)((sequence >> 16) & 0xffu);
		record_pointer[3] = (unsigned char)((sequence >> 24) & 0xffu);
		record_pointer[4] = (unsigned char)(length & 0xffu);
		record_pointer[5] = (unsigned char)((length >> 8) & 0xffu);
		record_pointer[6] = (unsigned char)((length >> 16) & 0xffu);
		record_pointer[7] = (unsigned char)((length >> 24) & 0xffu);

		for (byte = 0; byte < payload_size; byte++) {
			unsigned char value;
			if (byte < 64) {
				value = (unsigned char)((record * 17u + byte * 31u) & 0xffu);
			} else if (byte % 128 == 0) {
				value = (unsigned char)(record & 0xffu);
			} else {
				value = (unsigned char)((byte * 7u + record * 3u) & 0x07u);
			}
			record_pointer[8 + byte] = value;
		}
	}
	*length_out = record_count * record_size;
	return buffer;
}

static int TestRoundTripBoundaries(int *failures) {
	static const size_t sizes[] = {
		0, 1, 7, 8, 63, 64, 1023, 1024, 1025,
		65535, 65536, 65537, 131072, 131073, 300000
	};
	unsigned char *input;
	memory_stream_t packed;
	size_t index;

	input = (unsigned char *)malloc(300000);
	if (input == NULL) {
		printf("FAIL: allocation\n");
		return 1;
	}
	for (index = 0; index < 300000; index++) {
		input[index] = (unsigned char)((index * 1103515245u + 12345u) >> 16);
	}

	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		memset(&packed, 0, sizeof(packed));
		if (RoundTripBuffer(input, sizes[index], 4096, 6, &packed) != 0) {
			printf("FAIL: round trip size %zu\n", sizes[index]);
			(*failures)++;
		}
		MemoryStreamReset(&packed);

		memset(&packed, 0, sizeof(packed));
		if (RoundTripBuffer(input, sizes[index],
			DEMO_CODEC_DEFAULT_BLOCK_SIZE, 1, &packed) != 0) {
			printf("FAIL: default block round trip size %zu\n", sizes[index]);
			(*failures)++;
		}
		MemoryStreamReset(&packed);

		memset(&packed, 0, sizeof(packed));
		if (RoundTripBuffer(input, sizes[index], 4096, 0, &packed) != 0) {
			printf("FAIL: stored round trip size %zu\n", sizes[index]);
			(*failures)++;
		}
		MemoryStreamReset(&packed);
	}
	free(input);
	return 0;
}

static int TestLegacyPassthrough(int *failures) {
	unsigned char legacy[128];
	memory_stream_t stream;
	demo_io_t io;
	demo_codec_reader_t *reader;
	unsigned char output[128];
	size_t index;

	for (index = 0; index < sizeof(legacy); index++) {
		legacy[index] = (unsigned char)(index * 37u + 5u);
	}
	memset(&stream, 0, sizeof(stream));
	stream.data = legacy;
	stream.size = sizeof(legacy);
	memset(&io, 0, sizeof(io));
	io.read = MemoryStreamRead;
	io.user_data = &stream;
	reader = DemoCodec_ReaderOpen(&io);
	if (reader == NULL || DemoCodec_ReaderIsCompressed(reader)) {
		printf("FAIL: legacy stream was not passed through\n");
		(*failures)++;
	} else if (ReadAll(reader, output, sizeof(output)) != 0 ||
		memcmp(output, legacy, sizeof(legacy)) != 0) {
		printf("FAIL: legacy passthrough mismatch\n");
		(*failures)++;
	}
	DemoCodec_ReaderClose(reader);
	return 0;
}

static int TestCorruptionAndTruncation(int *failures) {
	unsigned char *plain;
	size_t plain_size;
	memory_stream_t packed;
	unsigned char *corrupt;
	memory_stream_t corrupt_stream;
	demo_io_t io;
	demo_codec_reader_t *reader;
	unsigned char output[4096];
	size_t index;

	plain = MakeDemoLikeStream(&plain_size);
	if (plain == NULL) {
		printf("FAIL: demo-like allocation\n");
		return 1;
	}
	memset(&packed, 0, sizeof(packed));
	if (RoundTripBuffer(plain, plain_size, 4096, 6, &packed) != 0) {
		printf("FAIL: corruption fixture round trip\n");
		(*failures)++;
		free(plain);
		MemoryStreamReset(&packed);
		return 1;
	}

	corrupt = (unsigned char *)malloc(packed.size);
	if (corrupt == NULL) {
		free(plain);
		MemoryStreamReset(&packed);
		return 1;
	}
	memcpy(corrupt, packed.data, packed.size);
	corrupt[DEMO_CODEC_HEADER_SIZE + DEMO_CODEC_FRAME_HEADER_SIZE + 10] ^= 0xff;
	memset(&corrupt_stream, 0, sizeof(corrupt_stream));
	corrupt_stream.data = corrupt;
	corrupt_stream.size = packed.size;
	memset(&io, 0, sizeof(io));
	io.read = MemoryStreamRead;
	io.user_data = &corrupt_stream;
	reader = DemoCodec_ReaderOpen(&io);
	if (reader == NULL) {
		printf("FAIL: corrupt reader allocation\n");
		(*failures)++;
	} else {
		int read_result = ReadAll(reader, output, sizeof(output));
		if (read_result == 0 && DemoCodec_ReaderError(reader) == NULL) {
			printf("FAIL: corrupted compressed block was accepted\n");
			(*failures)++;
		}
		DemoCodec_ReaderClose(reader);
	}
	free(corrupt);

	corrupt = (unsigned char *)malloc(packed.size);
	if (corrupt != NULL) {
		memcpy(corrupt, packed.data, packed.size);
		corrupt[DEMO_CODEC_HEADER_SIZE + 16] ^= 0xff;
		memset(&corrupt_stream, 0, sizeof(corrupt_stream));
		corrupt_stream.data = corrupt;
		corrupt_stream.size = packed.size;
		memset(&io, 0, sizeof(io));
		io.read = MemoryStreamRead;
		io.user_data = &corrupt_stream;
		reader = DemoCodec_ReaderOpen(&io);
		if (reader != NULL) {
			ReadAll(reader, output, sizeof(output));
			if (DemoCodec_ReaderError(reader) == NULL ||
				strstr(DemoCodec_ReaderError(reader), "checksum") == NULL) {
				printf("FAIL: bad CRC was not reported\n");
				(*failures)++;
			}
			DemoCodec_ReaderClose(reader);
		}
		free(corrupt);
	}

	for (index = 0; index < 8; index++) {
		size_t truncation = DEMO_CODEC_HEADER_SIZE + index * 3;
		if (truncation >= packed.size) {
			continue;
		}
		corrupt = (unsigned char *)malloc(truncation ? truncation : 1);
		if (corrupt == NULL) {
			continue;
		}
		memcpy(corrupt, packed.data, truncation);
		memset(&corrupt_stream, 0, sizeof(corrupt_stream));
		corrupt_stream.data = corrupt;
		corrupt_stream.size = truncation;
		memset(&io, 0, sizeof(io));
		io.read = MemoryStreamRead;
		io.user_data = &corrupt_stream;
		reader = DemoCodec_ReaderOpen(&io);
		if (reader != NULL) {
			ReadAll(reader, output, sizeof(output));
			if (DemoCodec_ReaderError(reader) == NULL) {
				printf("FAIL: truncated container length %zu accepted\n",
					truncation);
				(*failures)++;
			}
			DemoCodec_ReaderClose(reader);
		}
		free(corrupt);
	}

	free(plain);
	MemoryStreamReset(&packed);
	return 0;
}

static int TestRepresentativeCompression(int *failures) {
	unsigned char *plain;
	size_t plain_size;
	memory_stream_t packed;
	demo_io_t writer_io;
	demo_codec_writer_t *writer;
	demo_io_t reader_io;
	memory_stream_t reader_stream;
	demo_codec_reader_t *reader;
	demo_codec_stats_t writer_stats;
	demo_codec_stats_t reader_stats;
	unsigned char *decoded;
	clock_t start;
	double elapsed;
	size_t offset;

	plain = MakeDemoLikeStream(&plain_size);
	if (plain == NULL) {
		printf("FAIL: representative stream allocation\n");
		return 1;
	}
	memset(&packed, 0, sizeof(packed));
	memset(&writer_io, 0, sizeof(writer_io));
	writer_io.write = MemoryStreamWrite;
	writer_io.user_data = &packed;
	writer = DemoCodec_WriterOpen(&writer_io,
		DEMO_CODEC_DEFAULT_BLOCK_SIZE, 6);
	if (writer == NULL) {
		printf("FAIL: benchmark writer open\n");
		(*failures)++;
		free(plain);
		return 1;
	}
	for (offset = 0; offset < plain_size; offset += 4096) {
		size_t chunk = plain_size - offset < 4096 ? plain_size - offset : 4096;
		if (DemoCodec_WriterWrite(writer, plain + offset, chunk) != 0) {
			printf("FAIL: benchmark write\n");
			(*failures)++;
			break;
		}
	}
	DemoCodec_WriterStats(writer, &writer_stats);
	if (DemoCodec_WriterClose(writer) != 0) {
		printf("FAIL: benchmark close\n");
		(*failures)++;
		free(plain);
		MemoryStreamReset(&packed);
		return 1;
	}

	if (packed.size >= plain_size * 3 / 4) {
		printf("FAIL: representative stream did not shrink: %zu -> %zu\n",
			plain_size, packed.size);
		(*failures)++;
	}

	memset(&reader_stream, 0, sizeof(reader_stream));
	reader_stream.data = packed.data;
	reader_stream.size = packed.size;
	memset(&reader_io, 0, sizeof(reader_io));
	reader_io.read = MemoryStreamRead;
	reader_io.user_data = &reader_stream;
	reader = DemoCodec_ReaderOpen(&reader_io);
	decoded = (unsigned char *)malloc(plain_size);
	start = clock();
	if (reader == NULL || decoded == NULL ||
		ReadAll(reader, decoded, plain_size) != 0 ||
		memcmp(decoded, plain, plain_size) != 0) {
		printf("FAIL: benchmark round trip\n");
		(*failures)++;
	} else {
		elapsed = (double)(clock() - start) / (double)CLOCKS_PER_SEC;
		DemoCodec_ReaderStats(reader, &reader_stats);
		printf("demo codec benchmark: %zu plain bytes -> %zu container bytes "
			"(%.1f%%), %u blocks, decode %.3f s, %.1f MiB/s\n",
			plain_size, packed.size,
			100.0 * (double)packed.size / (double)plain_size,
			reader_stats.block_count, elapsed,
			plain_size / (1024.0 * 1024.0) / (elapsed > 0 ? elapsed : 1.0));
	}
	free(decoded);
	if (reader != NULL) {
		DemoCodec_ReaderClose(reader);
	}
	free(plain);
	MemoryStreamReset(&packed);
	return 0;
}

int main(void) {
	int failures = 0;

	TestRoundTripBoundaries(&failures);
	TestLegacyPassthrough(&failures);
	TestCorruptionAndTruncation(&failures);
	TestRepresentativeCompression(&failures);

	if (failures != 0) {
		printf("demo codec tests FAILED: %d\n", failures);
		return 1;
	}
	printf("demo codec tests PASSED\n");
	return 0;
}
