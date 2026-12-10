#define _POSIX_C_SOURCE 200809L

#include "../qcommon/demo_codec.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

#define DEMOPACK_BUFFER_SIZE (64u * 1024u)
#define DEMOPACK_MAX_MESSAGE 16384

static int FileReadCallback(void *buffer, int size, void *user_data) {
	FILE *file = (FILE *)user_data;
	size_t count;

	if (size < 0) {
		return -1;
	}
	count = fread(buffer, 1, (size_t)size, file);
	if (ferror(file)) {
		return -1;
	}
	return (int)count;
}

static int FileWriteCallback(const void *buffer, int size, void *user_data) {
	FILE *file = (FILE *)user_data;
	size_t count;

	if (size < 0) {
		return -1;
	}
	count = fwrite(buffer, 1, (size_t)size, file);
	if (ferror(file)) {
		return -1;
	}
	return (int)count;
}

static double NowSeconds(void) {
#if defined(__unix__) || defined(__APPLE__)
	struct timespec timestamp;

	clock_gettime(CLOCK_MONOTONIC, &timestamp);
	return (double)timestamp.tv_sec + (double)timestamp.tv_nsec / 1000000000.0;
#else
	return (double)clock() / (double)CLOCKS_PER_SEC;
#endif
}

static uint32_t LoadLe32(const unsigned char *value) {
	return (uint32_t)value[0]
		| ((uint32_t)value[1] << 8)
		| ((uint32_t)value[2] << 16)
		| ((uint32_t)value[3] << 24);
}

static void PrintUsage(FILE *output) {
	fprintf(output,
		"Usage:\n"
		"  q3demopack pack <input.dm_XX> <output.dm_XX> [level 0-9] [blockKiB]\n"
		"  q3demopack unpack <input.dm_XX|packed> <output.dm_XX>\n"
		"  q3demopack verify <packed.dm_XX> [original.dm_XX]\n"
		"  q3demopack bench <legacy.dm_XX> [iterations] [durationSeconds]\n"
		"  q3demopack make-sample <output> [mebibytes]\n");
}

static int PackFile(const char *input_path, const char *output_path,
	int level, uint32_t block_size) {
	FILE *input = NULL;
	FILE *output = NULL;
	demo_io_t output_io;
	demo_codec_writer_t *writer;
	demo_codec_stats_t stats;
	unsigned char buffer[DEMOPACK_BUFFER_SIZE];
	size_t count;
	double started;
	double elapsed;
	int result = 1;

	input = fopen(input_path, "rb");
	if (input == NULL) {
		fprintf(stderr, "cannot open input %s: %s\n", input_path,
			strerror(errno));
		return 1;
	}
	output = fopen(output_path, "wb");
	if (output == NULL) {
		fprintf(stderr, "cannot open output %s: %s\n", output_path,
			strerror(errno));
		goto cleanup;
	}

	memset(&output_io, 0, sizeof(output_io));
	output_io.write = FileWriteCallback;
	output_io.user_data = output;
	writer = DemoCodec_WriterOpen(&output_io, block_size, level);
	if (writer == NULL) {
		fprintf(stderr, "cannot create demo codec writer\n");
		goto cleanup;
	}

	started = NowSeconds();
	while ((count = fread(buffer, 1, sizeof(buffer), input)) > 0) {
		if (DemoCodec_WriterWrite(writer, buffer, count) != 0) {
			fprintf(stderr, "compression failed\n");
			DemoCodec_WriterClose(writer);
			goto cleanup;
		}
	}
	if (ferror(input)) {
		fprintf(stderr, "read failed for %s: %s\n", input_path,
			strerror(errno));
		DemoCodec_WriterClose(writer);
		goto cleanup;
	}

	DemoCodec_WriterStats(writer, &stats);
	if (DemoCodec_WriterClose(writer) != 0) {
		fprintf(stderr, "compression close failed\n");
		goto cleanup;
	}
	elapsed = NowSeconds() - started;

	printf("packed %s -> %s\n", input_path, output_path);
	printf("plain=%llu bytes container=%llu bytes blocks=%u ratio=%.2f%% "
		"saved=%.2f%% time=%.3fs throughput=%.1f MiB/s\n",
		(unsigned long long)stats.plain_bytes,
		(unsigned long long)stats.container_bytes,
		stats.block_count,
		stats.plain_bytes ? 100.0 * (double)stats.container_bytes /
			(double)stats.plain_bytes : 0.0,
		stats.plain_bytes ? 100.0 * (1.0 -
			(double)stats.container_bytes / (double)stats.plain_bytes) : 0.0,
		elapsed,
		stats.plain_bytes / (1024.0 * 1024.0) /
			(elapsed > 0.0 ? elapsed : 1.0));

	result = 0;
cleanup:
	if (output != NULL) {
		fclose(output);
	}
	if (input != NULL) {
		fclose(input);
	}
	return result;
}

static int UnpackFile(const char *input_path, const char *output_path) {
	FILE *input = NULL;
	FILE *output = NULL;
	demo_io_t input_io;
	demo_codec_reader_t *reader;
	demo_codec_stats_t stats;
	unsigned char buffer[DEMOPACK_BUFFER_SIZE];
	int count;
	int result = 1;

	input = fopen(input_path, "rb");
	if (input == NULL) {
		fprintf(stderr, "cannot open input %s: %s\n", input_path,
			strerror(errno));
		return 1;
	}
	output = fopen(output_path, "wb");
	if (output == NULL) {
		fprintf(stderr, "cannot open output %s: %s\n", output_path,
			strerror(errno));
		goto cleanup;
	}

	memset(&input_io, 0, sizeof(input_io));
	input_io.read = FileReadCallback;
	input_io.user_data = input;
	reader = DemoCodec_ReaderOpen(&input_io);
	if (reader == NULL) {
		fprintf(stderr, "cannot create demo codec reader\n");
		goto cleanup;
	}
	if (DemoCodec_ReaderError(reader) != NULL) {
		fprintf(stderr, "%s: %s\n", input_path,
			DemoCodec_ReaderError(reader));
		DemoCodec_ReaderClose(reader);
		goto cleanup;
	}

	while ((count = DemoCodec_ReaderRead(reader, buffer, sizeof(buffer))) > 0) {
		if (fwrite(buffer, 1, (size_t)count, output) != (size_t)count) {
			fprintf(stderr, "write failed for %s: %s\n", output_path,
				strerror(errno));
			DemoCodec_ReaderClose(reader);
			goto cleanup;
		}
	}
	if (count < 0 || DemoCodec_ReaderError(reader) != NULL) {
		fprintf(stderr, "decode failed: %s\n",
			DemoCodec_ReaderError(reader) ?
				DemoCodec_ReaderError(reader) : "unknown error");
		DemoCodec_ReaderClose(reader);
		goto cleanup;
	}

	DemoCodec_ReaderStats(reader, &stats);
	printf("unpacked %s -> %s (%s, %llu plain bytes, %u blocks)\n",
		input_path, output_path,
		DemoCodec_ReaderIsCompressed(reader) ? "compressed" : "legacy passthrough",
		(unsigned long long)stats.plain_bytes, stats.block_count);
	DemoCodec_ReaderClose(reader);
	result = 0;
cleanup:
	if (output != NULL) {
		fclose(output);
	}
	if (input != NULL) {
		fclose(input);
	}
	return result;
}

static int VerifyAgainstOriginal(const char *packed_path,
	const char *original_path) {
	FILE *packed_file = NULL;
	FILE *original_file = NULL;
	demo_io_t packed_io;
	demo_codec_reader_t *reader;
	unsigned char packed_buffer[DEMOPACK_BUFFER_SIZE];
	unsigned char original_buffer[DEMOPACK_BUFFER_SIZE];
	size_t total = 0;
	int count;
	int result = 1;
	int extra_byte;

	packed_file = fopen(packed_path, "rb");
	original_file = fopen(original_path, "rb");
	if (packed_file == NULL || original_file == NULL) {
		fprintf(stderr, "cannot open verification files: %s\n",
			strerror(errno));
		goto cleanup;
	}

	memset(&packed_io, 0, sizeof(packed_io));
	packed_io.read = FileReadCallback;
	packed_io.user_data = packed_file;
	reader = DemoCodec_ReaderOpen(&packed_io);
	if (reader == NULL || DemoCodec_ReaderError(reader) != NULL) {
		fprintf(stderr, "cannot read packed demo: %s\n",
			reader ? DemoCodec_ReaderError(reader) : "allocation failed");
		if (reader != NULL) {
			DemoCodec_ReaderClose(reader);
		}
		goto cleanup;
	}

	for (;;) {
		size_t original_count;

		count = DemoCodec_ReaderRead(reader, packed_buffer,
			sizeof(packed_buffer));
		if (count < 0) {
			fprintf(stderr, "verification decode failed: %s\n",
				DemoCodec_ReaderError(reader));
			DemoCodec_ReaderClose(reader);
			goto cleanup;
		}
		if (count == 0) {
			break;
		}
		original_count = fread(original_buffer, 1, (size_t)count,
			original_file);
		if (original_count != (size_t)count ||
			memcmp(packed_buffer, original_buffer, (size_t)count) != 0) {
			fprintf(stderr, "byte mismatch at offset %zu\n", total);
			DemoCodec_ReaderClose(reader);
			goto cleanup;
		}
		total += (size_t)count;
	}

	extra_byte = fgetc(original_file);
	DemoCodec_ReaderClose(reader);
	if (extra_byte != EOF || ferror(original_file)) {
		fprintf(stderr, "original demo has extra or unreadable bytes\n");
		goto cleanup;
	}

	printf("VERIFIED %s and %s are byte-identical after decode (%llu bytes)\n",
		packed_path, original_path, (unsigned long long)total);
	result = 0;
cleanup:
	if (original_file != NULL) {
		fclose(original_file);
	}
	if (packed_file != NULL) {
		fclose(packed_file);
	}
	return result;
}

static int VerifyContainer(const char *path) {
	FILE *file;
	demo_io_t io;
	demo_codec_reader_t *reader;
	unsigned char buffer[DEMOPACK_BUFFER_SIZE];
	uint64_t checksum = 1469598103934665603ULL;
	size_t total = 0;
	int count;

	file = fopen(path, "rb");
	if (file == NULL) {
		fprintf(stderr, "cannot open %s: %s\n", path, strerror(errno));
		return 1;
	}
	memset(&io, 0, sizeof(io));
	io.read = FileReadCallback;
	io.user_data = file;
	reader = DemoCodec_ReaderOpen(&io);
	if (reader == NULL) {
		fclose(file);
		return 1;
	}
	while ((count = DemoCodec_ReaderRead(reader, buffer, sizeof(buffer))) > 0) {
		int index;
		for (index = 0; index < count; index++) {
			checksum ^= buffer[index];
			checksum *= 1099511628211ULL;
		}
		total += (size_t)count;
	}
	if (count < 0 || DemoCodec_ReaderError(reader) != NULL) {
		fprintf(stderr, "verify failed: %s\n",
			DemoCodec_ReaderError(reader));
		DemoCodec_ReaderClose(reader);
		fclose(file);
		return 1;
	}
	printf("VERIFIED %s: %s, %llu plain bytes, checksum %016llx\n",
		path, DemoCodec_ReaderIsCompressed(reader) ? "compressed" : "legacy",
		(unsigned long long)total, (unsigned long long)checksum);
	DemoCodec_ReaderClose(reader);
	fclose(file);
	return 0;
}

static int ReadExactFile(FILE *file, void *buffer, size_t length) {
	unsigned char *pointer = (unsigned char *)buffer;
	size_t offset = 0;

	while (offset < length) {
		size_t count = fread(pointer + offset, 1, length - offset, file);
		if (count == 0) {
			return ferror(file) ? -1 : 0;
		}
		offset += count;
	}
	return 1;
}

static int ReadExactCodec(demo_codec_reader_t *reader, void *buffer,
	size_t length) {
	unsigned char *pointer = (unsigned char *)buffer;
	size_t offset = 0;

	while (offset < length) {
		int count = DemoCodec_ReaderRead(reader, pointer + offset,
			length - offset);
		if (count < 0) {
			return -1;
		}
		if (count == 0) {
			return 0;
		}
		offset += (size_t)count;
	}
	return 1;
}

static uint64_t RunFramingRaw(FILE *file, uint64_t *record_count) {
	unsigned char header[8];
	unsigned char payload[DEMOPACK_MAX_MESSAGE];
	uint64_t checksum = 1469598103934665603ULL;
	uint32_t length;
	int result;

	*record_count = 0;
	while ((result = ReadExactFile(file, header, sizeof(header))) == 1) {
		int index;
		length = LoadLe32(header + 4);
		for (index = 0; index < 8; index++) {
			checksum ^= header[index];
			checksum *= 1099511628211ULL;
		}
		if (length == 0xffffffffu) {
			break;
		}
		if (length > DEMOPACK_MAX_MESSAGE) {
			return UINT64_MAX;
		}
		if (length != 0 &&
			ReadExactFile(file, payload, length) != 1) {
			return UINT64_MAX;
		}
		for (index = 0; index < (int)length; index++) {
			checksum ^= payload[index];
			checksum *= 1099511628211ULL;
		}
		(*record_count)++;
	}
	return checksum;
}

static uint64_t RunFramingCodec(demo_codec_reader_t *reader,
	uint64_t *record_count) {
	unsigned char header[8];
	unsigned char payload[DEMOPACK_MAX_MESSAGE];
	uint64_t checksum = 1469598103934665603ULL;
	uint32_t length;
	int result;

	*record_count = 0;
	while ((result = ReadExactCodec(reader, header, sizeof(header))) == 1) {
		int index;
		length = LoadLe32(header + 4);
		for (index = 0; index < 8; index++) {
			checksum ^= header[index];
			checksum *= 1099511628211ULL;
		}
		if (length == 0xffffffffu) {
			break;
		}
		if (length > DEMOPACK_MAX_MESSAGE) {
			return UINT64_MAX;
		}
		if (length != 0 &&
			ReadExactCodec(reader, payload, length) != 1) {
			return UINT64_MAX;
		}
		for (index = 0; index < (int)length; index++) {
			checksum ^= payload[index];
			checksum *= 1099511628211ULL;
		}
		(*record_count)++;
	}
	return checksum;
}

static int BenchFile(const char *input_path, int iterations,
	double playback_duration_seconds) {
	char temp_path[4096];
	const char *temp_template = "/tmp/q3demopack-bench-XXXXXX";
	int temp_fd;
	FILE *temp_file;
	demo_io_t output_io;
	demo_codec_writer_t *writer;
	FILE *input;
	unsigned char buffer[DEMOPACK_BUFFER_SIZE];
	size_t count;
	int iteration;
	double raw_best = 1e300;
	double codec_best = 1e300;
	uint64_t raw_records = 0;
	uint64_t codec_records = 0;
	uint64_t raw_checksum = 0;
	uint64_t codec_checksum = 0;
	int codec_failed = 0;

	if (iterations <= 0) {
		iterations = 3;
	}
	snprintf(temp_path, sizeof(temp_path), "%s", temp_template);
	temp_fd = mkstemp(temp_path);
	if (temp_fd < 0) {
		fprintf(stderr, "cannot create benchmark temp file: %s\n",
			strerror(errno));
		return 1;
	}
	temp_file = fdopen(temp_fd, "wb");
	if (temp_file == NULL) {
		close(temp_fd);
		unlink(temp_path);
		return 1;
	}

	input = fopen(input_path, "rb");
	if (input == NULL) {
		fprintf(stderr, "cannot open %s: %s\n", input_path, strerror(errno));
		fclose(temp_file);
		unlink(temp_path);
		return 1;
	}
	memset(&output_io, 0, sizeof(output_io));
	output_io.write = FileWriteCallback;
	output_io.user_data = temp_file;
	writer = DemoCodec_WriterOpen(&output_io,
		DEMO_CODEC_DEFAULT_BLOCK_SIZE, 6);
	if (writer == NULL) {
		fclose(input);
		fclose(temp_file);
		unlink(temp_path);
		return 1;
	}
	while ((count = fread(buffer, 1, sizeof(buffer), input)) > 0) {
		if (DemoCodec_WriterWrite(writer, buffer, count) != 0) {
			DemoCodec_WriterClose(writer);
			fclose(input);
			fclose(temp_file);
			unlink(temp_path);
			return 1;
		}
	}
	DemoCodec_WriterClose(writer);
	fclose(input);
	fclose(temp_file);

	for (iteration = 0; iteration < iterations; iteration++) {
		FILE *raw_file = fopen(input_path, "rb");
		double started;
		double elapsed;
		uint64_t records;
		uint64_t checksum;

		if (raw_file == NULL) {
			fprintf(stderr, "cannot reopen %s: %s\n", input_path,
				strerror(errno));
			unlink(temp_path);
			return 1;
		}
		started = NowSeconds();
		checksum = RunFramingRaw(raw_file, &records);
		elapsed = NowSeconds() - started;
		fclose(raw_file);
		if (checksum == UINT64_MAX) {
			fprintf(stderr, "raw benchmark framing failed\n");
			unlink(temp_path);
			return 1;
		}
		if (elapsed < raw_best) {
			raw_best = elapsed;
			raw_records = records;
			raw_checksum = checksum;
		}
	}

	for (iteration = 0; iteration < iterations; iteration++) {
		FILE *packed_file = fopen(temp_path, "rb");
		demo_io_t reader_io;
		demo_codec_reader_t *reader;
		double started;
		double elapsed;
		uint64_t records;
		uint64_t checksum;

		if (packed_file == NULL) {
			fprintf(stderr, "cannot reopen packed benchmark file\n");
			unlink(temp_path);
			return 1;
		}
		memset(&reader_io, 0, sizeof(reader_io));
		reader_io.read = FileReadCallback;
		reader_io.user_data = packed_file;
		reader = DemoCodec_ReaderOpen(&reader_io);
		if (reader == NULL || DemoCodec_ReaderError(reader) != NULL) {
			fprintf(stderr, "cannot open packed benchmark file\n");
			if (reader != NULL) {
				DemoCodec_ReaderClose(reader);
			}
			fclose(packed_file);
			unlink(temp_path);
			return 1;
		}
		started = NowSeconds();
		checksum = RunFramingCodec(reader, &records);
		elapsed = NowSeconds() - started;
		codec_failed = DemoCodec_ReaderError(reader) != NULL;
		DemoCodec_ReaderClose(reader);
		fclose(packed_file);
		if (checksum == UINT64_MAX || codec_failed) {
			fprintf(stderr, "codec benchmark framing failed\n");
			unlink(temp_path);
			return 1;
		}
		if (elapsed < codec_best) {
			codec_best = elapsed;
			codec_records = records;
			codec_checksum = checksum;
		}
	}

	printf("benchmark %s (%d iterations, best wall time)\n",
		input_path, iterations);
	printf("legacy framing: %.3f s, %llu records, checksum %016llx\n",
		raw_best, (unsigned long long)raw_records,
		(unsigned long long)raw_checksum);
	printf("codec framing:  %.3f s, %llu records, checksum %016llx\n",
		codec_best, (unsigned long long)codec_records,
		(unsigned long long)codec_checksum);
	printf("file-framing diagnostic ratio: %.3f\n",
		raw_best > 0.0 ? codec_best / raw_best : 0.0);
	printf("checksums match: %s\n",
		raw_checksum == codec_checksum && raw_records == codec_records
			? "yes" : "no");

	if (playback_duration_seconds > 0.0) {
		double incremental_seconds = codec_best - raw_best;
		double projected_ratio;

		if (incremental_seconds < 0.0) {
			incremental_seconds = 0.0;
		}
		projected_ratio = 1.0 + incremental_seconds /
			playback_duration_seconds;
		printf("paced playback budget: %.1f s match, added codec/framing "
			"time %.3f s, projected total ratio %.4f (limit 1.20): %s\n",
			playback_duration_seconds, incremental_seconds,
			projected_ratio, projected_ratio <= 1.20 ? "PASS" : "FAIL");
		if (projected_ratio > 1.20) {
			unlink(temp_path);
			return 1;
		}
	}

	unlink(temp_path);
	return raw_checksum == codec_checksum && raw_records == codec_records
		? 0 : 1;
}

static int MakeSample(const char *output_path, unsigned mebibytes) {
	FILE *output = fopen(output_path, "wb");
	const size_t payload_size = 1024;
	const size_t record_size = 8 + payload_size;
	unsigned char record[DEMOPACK_BUFFER_SIZE];
	unsigned long long target_bytes = (unsigned long long)mebibytes * 1024u *
		1024u;
	unsigned long long written = 0;
	uint32_t sequence = 0;

	if (output == NULL) {
		fprintf(stderr, "cannot open %s: %s\n", output_path,
			strerror(errno));
		return 1;
	}
	while (written < target_bytes) {
		size_t record_index;
		uint32_t length = (uint32_t)payload_size;

		sequence++;
		record[0] = (unsigned char)(sequence & 0xffu);
		record[1] = (unsigned char)((sequence >> 8) & 0xffu);
		record[2] = (unsigned char)((sequence >> 16) & 0xffu);
		record[3] = (unsigned char)((sequence >> 24) & 0xffu);
		record[4] = (unsigned char)(length & 0xffu);
		record[5] = (unsigned char)((length >> 8) & 0xffu);
		record[6] = (unsigned char)((length >> 16) & 0xffu);
		record[7] = (unsigned char)((length >> 24) & 0xffu);
		for (record_index = 0; record_index < payload_size; record_index++) {
			unsigned char value;
			if (record_index < 64) {
				value = (unsigned char)((sequence * 17u +
					record_index * 31u) & 0xffu);
			} else if (record_index % 128 == 0) {
				value = (unsigned char)(sequence & 0xffu);
			} else {
				value = (unsigned char)((record_index * 7u +
					sequence * 3u) & 0x07u);
			}
			record[8 + record_index] = value;
		}
		if (fwrite(record, 1, record_size, output) != record_size) {
			fprintf(stderr, "write failed: %s\n", strerror(errno));
			fclose(output);
			return 1;
		}
		written += record_size;
	}
	fclose(output);
	printf("wrote %llu demo-like bytes to %s\n", written, output_path);
	return 0;
}

int main(int argc, char **argv) {
	if (argc < 2 || strcmp(argv[1], "help") == 0 ||
		strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
		PrintUsage(stdout);
		return argc < 2 ? 1 : 0;
	}

	if (strcmp(argv[1], "pack") == 0) {
		int level = 6;
		uint32_t block_size = DEMO_CODEC_DEFAULT_BLOCK_SIZE;
		if (argc < 4) {
			PrintUsage(stderr);
			return 1;
		}
		if (argc >= 5) {
			level = atoi(argv[4]);
			if (level < 0 || level > 9) {
				fprintf(stderr, "level must be between 0 and 9\n");
				return 1;
			}
		}
		if (argc >= 6) {
			int block_kib = atoi(argv[5]);
			if (block_kib < 1 || block_kib > 1024) {
				fprintf(stderr, "blockKiB must be between 1 and 1024\n");
				return 1;
			}
			block_size = (uint32_t)block_kib * 1024u;
		}
		return PackFile(argv[2], argv[3], level, block_size);
	}

	if (strcmp(argv[1], "unpack") == 0) {
		if (argc != 4) {
			PrintUsage(stderr);
			return 1;
		}
		return UnpackFile(argv[2], argv[3]);
	}

	if (strcmp(argv[1], "verify") == 0) {
		if (argc == 3) {
			return VerifyContainer(argv[2]);
		}
		if (argc == 4) {
			return VerifyAgainstOriginal(argv[2], argv[3]);
		}
		PrintUsage(stderr);
		return 1;
	}

	if (strcmp(argv[1], "bench") == 0) {
		int iterations = argc >= 4 ? atoi(argv[3]) : 3;
		double duration_seconds = argc >= 5 ? atof(argv[4]) : 0.0;
		if (argc < 3) {
			PrintUsage(stderr);
			return 1;
		}
		return BenchFile(argv[2], iterations, duration_seconds);
	}

	if (strcmp(argv[1], "make-sample") == 0) {
		unsigned mebibytes = argc >= 4 ? (unsigned)atoi(argv[3]) : 16u;
		if (argc < 3 || mebibytes == 0 || mebibytes > 4096) {
			PrintUsage(stderr);
			return 1;
		}
		return MakeSample(argv[2], mebibytes);
	}

	fprintf(stderr, "unknown command: %s\n", argv[1]);
	PrintUsage(stderr);
	return 1;
}
