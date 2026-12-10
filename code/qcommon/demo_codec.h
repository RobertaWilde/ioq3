#ifndef Q3_DEMO_CODEC_H
#define Q3_DEMO_CODEC_H

#include <stddef.h>
#include <stdint.h>

/*
Lossless container for the legacy length-prefixed demo byte stream.

The codec is deliberately transport-independent: the client connects it to
FS_Read/FS_Write, while the standalone packer and unit tests connect it to
FILE* or memory buffers.  Decompression always reconstructs the exact legacy
demo bytes, so the existing demo parser and deterministic replay path remain
unchanged.
*/

#define DEMO_CODEC_MAGIC "Q3DMC001"
#define DEMO_CODEC_MAGIC_SIZE 8u
#define DEMO_CODEC_VERSION 1u
#define DEMO_CODEC_HEADER_SIZE 24u
#define DEMO_CODEC_FRAME_HEADER_SIZE 20u

#define DEMO_CODEC_MIN_BLOCK_SIZE 1024u
#define DEMO_CODEC_DEFAULT_BLOCK_SIZE (64u * 1024u)
#define DEMO_CODEC_MAX_BLOCK_SIZE (1024u * 1024u)

#define DEMO_CODEC_FRAME_LAST 0x1u

typedef struct demo_io_s {
	int (*read)(void *buffer, int size, void *user_data);
	int (*write)(const void *buffer, int size, void *user_data);
	void *user_data;
} demo_io_t;

typedef struct demo_codec_writer_s demo_codec_writer_t;
typedef struct demo_codec_reader_s demo_codec_reader_t;

typedef struct demo_codec_stats_s {
	uint64_t plain_bytes;
	uint64_t container_bytes;
	uint32_t block_count;
	uint32_t crc_errors;
} demo_codec_stats_t;

demo_codec_writer_t *DemoCodec_WriterOpen(const demo_io_t *io,
	uint32_t block_size, int compression_level);
int DemoCodec_WriterWrite(demo_codec_writer_t *writer,
	const void *data, size_t length);
int DemoCodec_WriterClose(demo_codec_writer_t *writer);
void DemoCodec_WriterFree(demo_codec_writer_t *writer);
void DemoCodec_WriterStats(const demo_codec_writer_t *writer,
	demo_codec_stats_t *stats);

demo_codec_reader_t *DemoCodec_ReaderOpen(const demo_io_t *io);
int DemoCodec_ReaderRead(demo_codec_reader_t *reader,
	void *buffer, size_t length);
void DemoCodec_ReaderClose(demo_codec_reader_t *reader);
int DemoCodec_ReaderIsCompressed(const demo_codec_reader_t *reader);
const char *DemoCodec_ReaderError(const demo_codec_reader_t *reader);
void DemoCodec_ReaderStats(const demo_codec_reader_t *reader,
	demo_codec_stats_t *stats);

#endif
