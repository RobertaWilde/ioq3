#define _POSIX_C_SOURCE 200809L
/*
===========================================================================

dchunk_tool.c -- standalone test/inspection CLI for the DCHUNK demo
container.  Build:

    gcc -std=c99 -Wall -Wextra -O2 -I../../qcommon \
        dchunk_tool.c ../../qcommon/demo_chunk.c -lz -o dchunk_tool

Subcommands:
    selftest                 functional + boundary tests (fast, small files)
    gen <file> <mb>          generate a ~<mb> MiB synthetic chunked demo
    perf <file> [iters]      time random frame seeks (200 ms gate)
    info <file>              print header/index summary
    verify <file>            sequentially validate every record
    seek <file> <frame>      seek to a frame and show the record
    pack <legacy.dm> <out>   wrap a legacy flat demo into DCHUNK
    unpack <in> <out>        extract the exact legacy byte stream

===========================================================================
*/

#include "demo_chunk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>
#include <zlib.h>

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1.0e6;
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *p, uint64_t v)
{
	put_le32(p, (uint32_t)v);
	put_le32(p + 4, (uint32_t)(v >> 32));
}

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p)
{
	return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

/* xorshift32 deterministic PRNG */
typedef struct { uint32_t s; } rng_t;

static uint32_t rng_next(rng_t *r)
{
	uint32_t x = r->s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	r->s = x;
	return x;
}

#define PAYLOAD_MAGIC 0x31524344u /* "DCR1" */

/* Deterministic payload for record index i; the verifier regenerates it. */
static uint32_t make_payload(uint32_t seed, uint32_t i, uint8_t *out, uint32_t cap)
{
	rng_t rng;
	uint32_t len = 24 + (i * 37u + seed) % (cap - 24);
	uint32_t k;
	uint32_t mode = i % 4;

	if (len > cap)
		len = cap;
	put_le32(out + 0, PAYLOAD_MAGIC);
	put_le32(out + 4, i);
	put_le32(out + 8, seed);
	put_le32(out + 12, len);
	rng.s = seed ^ (i * 2654435761u) ^ 0x9e3779b9u;
	for (k = 16; k < len; k++) {
		switch (mode) {
		case 0: out[k] = (uint8_t)(rng_next(&rng) >> 24); break;
		case 1: out[k] = (uint8_t)(k * 7 + i); break;
		case 2: out[k] = (uint8_t)(0xA5 ^ (k & 0x1f)); break;
		default: out[k] = (uint8_t)((rng_next(&rng) % 251) + 1); break;
		}
	}
	return len;
}

static int write_file_all(const char *path, const void *data, size_t len)
{
	FILE *f = fopen(path, "wb");
	if (!f) { perror(path); return -1; }
	if (len && fwrite(data, 1, len, f) != len) {
		perror("fwrite"); fclose(f); return -1;
	}
	if (fclose(f) != 0) { perror("fclose"); return -1; }
	return 0;
}

static uint8_t *read_file_all(const char *path, size_t *outLen)
{
	FILE *f = fopen(path, "rb");
	struct stat st;
	uint8_t *buf;
	size_t rd;
	if (!f) { perror(path); return NULL; }
	if (fstat(fileno(f), &st) != 0) { perror("fstat"); fclose(f); return NULL; }
	buf = (uint8_t *)malloc((size_t)st.st_size ? (size_t)st.st_size : 1);
	if (!buf) { fclose(f); return NULL; }
	rd = fread(buf, 1, (size_t)st.st_size, f);
	fclose(f);
	if (rd != (size_t)st.st_size) { free(buf); return NULL; }
	*outLen = rd;
	return buf;
}

static int copy_file(const char *src, const char *dst)
{
	FILE *in = fopen(src, "rb");
	FILE *out;
	uint8_t buf[65536];
	size_t n;
	if (!in) { perror(src); return -1; }
	out = fopen(dst, "wb");
	if (!out) { perror(dst); fclose(in); return -1; }
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
		if (fwrite(buf, 1, n, out) != n) {
			perror("copy write"); fclose(in); fclose(out); return -1;
		}
	}
	fclose(in);
	if (fclose(out) != 0) { perror("copy close"); return -1; }
	return 0;
}

/* Read exactly n bytes through a DChunk byte stream. */
static int reader_read_exact(dchunk_reader_t *r, void *buf, uint32_t n)
{
	uint8_t *p = (uint8_t *)buf;
	uint32_t got = 0;
	while (got < n) {
		int rd = DChunk_Read(r, p + got, n - got);
		if (rd <= 0)
			return -1;
		got += (uint32_t)rd;
	}
	return 0;
}

static int find_entry_by_chunk(const dchunk_index_t *idx, uint32_t chunkId,
                               uint32_t *positionOut)
{
	uint32_t i;
	for (i = 0; i < idx->count; i++) {
		if (idx->entries[i].chunkId == chunkId) {
			*positionOut = i;
			return 0;
		}
	}
	return -1;
}

/* ------------------------------------------------------------------ */
/* hand-built forward/backward-compatibility fixtures                  */
/* ------------------------------------------------------------------ */

/* Writes a DCHUNK file with two chunks, each containing one framed
   record.
   future=1: format/index version 2, unknown header TLV tag plus a known
             game TLV, 64-byte index stride with extra field bytes (new
             fields added by a hypothetical newer version).
   future=0: v1 header without TLV and a 44-byte base-only index stride
             (reserved fields removed by a hypothetical older/trimmed
             writer). */
static int build_variant_fixture(const char *path, int future)
{
	FILE *f = fopen(path, "wb");
	uint8_t hdr[DCHUNK_FILE_HEADER_FIXED_SIZE];
	uint8_t tlv[64];
	uint8_t fullHeader[128];
	uint8_t chunkHdr[DCHUNK_CHUNK_HEADER_SIZE];
	uint8_t payload[256];
	uint8_t framed[8 + sizeof(payload)];
	uint8_t comp[512];
	uint8_t idxHdr[DCHUNK_INDEX_HEADER_SIZE];
	uint8_t trailer[DCHUNK_TRAILER_SIZE];
	uLong compLen;
	uint32_t headerSize, tlvLen = 0;
	uint64_t chunkOff[2];
	uint32_t chunkRawLen[2];
	uint32_t chunkCompLen[2];
	uint32_t chunkCrc[2];
	uint32_t j;

	if (!f) { perror(path); return -1; }

	memset(hdr, 0, sizeof(hdr));
	memcpy(hdr, DCHUNK_FILE_MAGIC, 4);
	put_le16(hdr + 4, future ? 2 : DCHUNK_FORMAT_VERSION);
	if (future) {
		put_le16(tlv + tlvLen, 0xffff); tlvLen += 2;   /* unknown tag */
		put_le16(tlv + tlvLen, 16);      tlvLen += 2;
		memset(tlv + tlvLen, 0x7f, 16);  tlvLen += 16;
		put_le16(tlv + tlvLen, DCHUNK_TLV_GAME); tlvLen += 2;
		put_le16(tlv + tlvLen, 4);                tlvLen += 2;
		memcpy(tlv + tlvLen, "modX", 4);          tlvLen += 4;
	}
	headerSize = DCHUNK_FILE_HEADER_FIXED_SIZE + tlvLen;
	put_le16(hdr + 6, (uint16_t)headerSize);
	put_le32(hdr + 8, 0);
	put_le32(hdr + 12, 0); /* crc field zero while computing */
	put_le32(hdr + 16, 71);
	put_le32(hdr + 20, 4096);
	put_le16(hdr + 24, DCHUNK_COMP_ZLIB);
	put_le16(hdr + 26, 6);
	put_le32(hdr + 28, tlvLen);

	memcpy(fullHeader, hdr, sizeof(hdr));
	if (tlvLen)
		memcpy(fullHeader + sizeof(hdr), tlv, tlvLen);
	put_le32(hdr + 12, DChunk_Crc32(fullHeader, headerSize));

	if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) goto fail;
	if (tlvLen && fwrite(tlv, 1, tlvLen, f) != tlvLen) goto fail;

	for (j = 0; j < 2; j++) {
		uint32_t plen = make_payload(0x1234, 100 + j, payload, sizeof(payload));
		uint32_t frame = 5000 + j * 10;

		chunkOff[j] = (uint64_t)ftell(f);
		put_le32(framed + 0, frame);
		put_le32(framed + 4, plen);
		memcpy(framed + 8, payload, plen);
		chunkRawLen[j] = 8 + plen;
		chunkCrc[j] = DChunk_Crc32(framed, chunkRawLen[j]);

		compLen = sizeof(comp);
		if (compress2(comp, &compLen, framed, chunkRawLen[j], 6) != Z_OK)
			goto fail;
		chunkCompLen[j] = (uint32_t)compLen;

		memset(chunkHdr, 0, sizeof(chunkHdr));
		memcpy(chunkHdr, DCHUNK_CHUNK_MAGIC, 4);
		put_le32(chunkHdr + 4, j);
		put_le32(chunkHdr + 12, frame);
		put_le32(chunkHdr + 16, chunkRawLen[j]);
		put_le32(chunkHdr + 20, chunkCompLen[j]);
		put_le16(chunkHdr + 24, DCHUNK_COMP_ZLIB);
		put_le16(chunkHdr + 26, 6);
		put_le32(chunkHdr + 28, chunkCrc[j]);
		if (fwrite(chunkHdr, 1, sizeof(chunkHdr), f) != sizeof(chunkHdr))
			goto fail;
		if (fwrite(comp, 1, chunkCompLen[j], f) != chunkCompLen[j])
			goto fail;
	}

	{
		uint32_t entrySize = future ? 64u : DCHUNK_INDEX_ENTRY_BASE_SIZE;
		uint32_t blobLen = 2 * entrySize;
		uint8_t *blob = (uint8_t *)calloc(1, blobLen);
		uint64_t indexOff = (uint64_t)ftell(f);
		if (!blob) goto fail;
		for (j = 0; j < 2; j++) {
			uint8_t *e = blob + (size_t)j * entrySize;
			put_le64(e + 0, chunkOff[j]);
			put_le32(e + 8, j);
			put_le32(e + 12, 5000 + j * 10);
			put_le32(e + 16, chunkRawLen[j]);
			put_le32(e + 20, chunkCompLen[j]);
			put_le16(e + 24, DCHUNK_COMP_ZLIB);
			put_le16(e + 26, 6);
			put_le32(e + 28, chunkCrc[j]);
			put_le32(e + 32, 0);
			if (future)
				memset(e + 44, 0xEE, entrySize - 44);
		}
		memset(idxHdr, 0, sizeof(idxHdr));
		memcpy(idxHdr, DCHUNK_INDEX_MAGIC, 4);
		put_le16(idxHdr + 4, future ? 2 : DCHUNK_INDEX_VERSION);
		put_le16(idxHdr + 6, (uint16_t)entrySize);
		put_le32(idxHdr + 8, 2);
		put_le32(idxHdr + 12, DChunk_Crc32(blob, blobLen));
		if (fwrite(idxHdr, 1, sizeof(idxHdr), f) != sizeof(idxHdr)) {
			free(blob); goto fail;
		}
		if (fwrite(blob, 1, blobLen, f) != blobLen) {
			free(blob); goto fail;
		}
		free(blob);

		memset(trailer, 0, sizeof(trailer));
		memcpy(trailer, DCHUNK_TRAILER_MAGIC, 4);
		put_le16(trailer + 4, DCHUNK_TRAILER_VERSION);
		put_le64(trailer + 8, indexOff);
		put_le32(trailer + 16, DCHUNK_INDEX_HEADER_SIZE + blobLen);
		put_le32(trailer + 20, DChunk_Crc32(trailer, DCHUNK_TRAILER_SIZE - 4));
		if (fwrite(trailer, 1, sizeof(trailer), f) != sizeof(trailer))
			goto fail;
	}
	if (fclose(f) != 0) return -1;
	return 0;

fail:
	fclose(f);
	return -1;
}

/* ------------------------------------------------------------------ */
/* selftest                                                           */
/* ------------------------------------------------------------------ */

static int g_failures = 0;

#define CHECK(cond, ...) do { \
	if (cond) { printf("  [PASS] " __VA_ARGS__); printf("\n"); } \
	else { printf("  [FAIL] " __VA_ARGS__); printf("\n"); g_failures++; } \
} while (0)

static int run_roundtrip(const char *dir)
{
	char path[512], legacy[512], unpacked[512];
	FILE *f;
	dchunk_writer_t w;
	dchunk_reader_t r, rr;
	dchunk_io_t io, rio;
	dchunk_writer_params_t wp;
	uint32_t i;
	const uint32_t N = 3000;
	const uint32_t SEED = 0xC0FFEEu;
	uint8_t payload[600];
	uint8_t expected[600];
	uint8_t recBuf[8];

	snprintf(path, sizeof(path), "%s/round.q3dc", dir);
	snprintf(legacy, sizeof(legacy), "%s/legacy.dm", dir);
	snprintf(unpacked, sizeof(unpacked), "%s/unpacked.dm", dir);

	/* Equivalent legacy stream: framed records + -1/-1 terminator. */
	f = fopen(legacy, "wb");
	if (!f) { perror("legacy"); return -1; }
	for (i = 0; i < N; i++) {
		uint32_t plen = make_payload(SEED, i, payload, sizeof(payload));
		uint8_t hdr[8];
		put_le32(hdr, 1000 + i);
		put_le32(hdr + 4, plen);
		fwrite(hdr, 1, 8, f);
		fwrite(payload, 1, plen, f);
	}
	{
		uint8_t term[8] = { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff };
		fwrite(term, 1, 8, f);
	}
	fclose(f);

	/* Write the chunked container through the writer API. */
	f = fopen(path, "wb");
	if (!f) { perror(path); return -1; }
	DChunk_IoInitStdio(&io, f);
	memset(&wp, 0, sizeof(wp));
	wp.targetChunkBytes = 4096;
	wp.compMethod = DCHUNK_COMP_ZLIB;
	wp.compLevel = 6;
	wp.protocol = 71;
	wp.game = "baseq3";
	wp.generator = "dchunk_tool";
	if (DChunk_WriterInit(&w, &io, &wp) != DCHUNK_OK) {
		printf("WriterInit failed: %s\n", w.errMsg); return -1;
	}
	for (i = 0; i < N; i++) {
		uint32_t plen = make_payload(SEED, i, payload, sizeof(payload));
		if (DChunk_WriteRecord(&w, 1000 + i, payload, plen) != DCHUNK_OK) {
			printf("WriteRecord %u failed: %s\n", i, w.errMsg);
			return -1;
		}
	}
	{
		uint8_t term[8] = { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff };
		DChunk_WriteRaw(&w, term, sizeof(term));
	}
	if (DChunk_Finish(&w) != DCHUNK_OK) {
		printf("Finish failed: %s\n", w.errMsg); return -1;
	}
	DChunk_WriterFree(&w);
	fclose(f);

	/* Sequential verification of every record. */
	f = fopen(path, "rb");
	DChunk_IoInitStdio(&io, f);
	CHECK(DChunk_ReaderOpen(&r, &io) == DCHUNK_OK, "roundtrip: open chunked file");
	CHECK(r.index.count > 20, "roundtrip: many chunks (got %u)", r.index.count);
	CHECK(r.info.protocol == 71, "roundtrip: protocol marker 71 (got %u)", r.info.protocol);
	CHECK(strcmp(r.info.game, "baseq3") == 0, "roundtrip: TLV game field (%s)", r.info.game);
	CHECK((r.index.flags & DCHUNK_READER_RECOVERED) == 0, "roundtrip: clean trailing index used");

	for (i = 0; i < N; i++) {
		uint32_t seq, len;
		if (reader_read_exact(&r, recBuf, 8) != 0) {
			printf("  [FAIL] roundtrip: header at record %u: %s\n",
			       i, DChunk_ReaderErrorString(&r));
			g_failures++; break;
		}
		seq = get_le32(recBuf);
		len = get_le32(recBuf + 4);
		if (seq != 1000 + i) {
			printf("  [FAIL] roundtrip: seq mismatch at %u: %u != %u\n",
			       i, seq, 1000 + i); g_failures++; break;
		}
		if (len > sizeof(expected)) {
			printf("  [FAIL] roundtrip: len %u too big at %u\n", len, i);
			g_failures++; break;
		}
		if (reader_read_exact(&r, expected, len) != 0) {
			printf("  [FAIL] roundtrip: payload at %u\n", i);
			g_failures++; break;
		}
		{
			uint32_t elen = make_payload(SEED, i, payload, sizeof(payload));
			if (elen != len || memcmp(expected, payload, len) != 0) {
				printf("  [FAIL] roundtrip: payload mismatch at %u\n", i);
				g_failures++; break;
			}
		}
	}
	if (i == N) {
		uint8_t term[8];
		CHECK(reader_read_exact(&r, term, 8) == 0 &&
		      memcmp(term, "\xff\xff\xff\xff\xff\xff\xff\xff", 8) == 0,
		      "roundtrip: legacy -1/-1 terminator preserved");
		CHECK(DChunk_GetError(&r) == DCHUNK_OK, "roundtrip: no reader error");
	}

	/* 50 random frame seeks, each landing on the exact record. */
	{
		rng_t seekRng;
		uint32_t k;
		int seekOk = 1;
		seekRng.s = 777;
		for (k = 0; k < 50; k++) {
			uint32_t target = rng_next(&seekRng) % N;
			uint32_t wantSeq = 1000 + target;
			uint8_t hb[8];
			uint32_t seq, len;
			int rc = DChunk_SeekFrame(&r, wantSeq);
			if (rc != DCHUNK_OK) {
				printf("  [FAIL] seek frame %u: rc=%d %s\n", wantSeq, rc,
				       DChunk_ReaderErrorString(&r));
				seekOk = 0; break;
			}
			if (reader_read_exact(&r, hb, 8) != 0) {
				printf("  [FAIL] seek: read after seek %u\n", wantSeq);
				seekOk = 0; break;
			}
			seq = get_le32(hb);
			len = get_le32(hb + 4);
			if (seq != wantSeq || len > sizeof(expected)) {
				printf("  [FAIL] seek: landed seq=%u len=%u for %u\n",
				       seq, len, wantSeq);
				seekOk = 0; break;
			}
			if (reader_read_exact(&r, expected, len) != 0) {
				printf("  [FAIL] seek: payload read target %u\n", target);
				seekOk = 0; break;
			}
			make_payload(SEED, target, payload, sizeof(payload));
			if (memcmp(expected, payload, len) != 0) {
				printf("  [FAIL] seek: payload mismatch target %u\n", target);
				seekOk = 0; break;
			}
		}
		CHECK(seekOk, "seek: 50 random frame seeks exact");
		CHECK(DChunk_SeekFrame(&r, 1000) == DCHUNK_OK, "seek: first frame");
		CHECK(DChunk_SeekFrame(&r, 1000 + N - 1) == DCHUNK_OK, "seek: last frame");
	}

	/* Index entries must each carry chunk location, start frame,
	   compression parameters and a checksum. */
	{
		uint32_t j;
		int structural = 1;
		for (j = 0; j < r.index.count; j++) {
			const dchunk_index_entry_t *e = &r.index.entries[j];
			if (e->offset < DCHUNK_FILE_HEADER_FIXED_SIZE ||
			    e->startFrame < 1000 || e->crc32 == 0 ||
			    (e->compMethod != DCHUNK_COMP_ZLIB &&
			     e->compMethod != DCHUNK_COMP_NONE) ||
			    e->compressedSize == 0 || e->uncompressedSize == 0) {
				structural = 0; break;
			}
		}
		CHECK(structural, "index: entries have offset/frame/params/crc");
	}
	DChunk_ReaderClose(&r);
	fclose(f);

	/* Unpack the chunked file and compare byte-for-byte with the
	   original legacy stream. */
	{
		size_t legacyLen, unpackedLen;
		uint8_t *a, *b;
		f = fopen(path, "rb");
		DChunk_IoInitStdio(&rio, f);
		if (DChunk_ReaderOpen(&rr, &rio) != DCHUNK_OK) {
			printf("  [FAIL] unpack: reopen\n"); g_failures++;
		} else {
			FILE *out = fopen(unpacked, "wb");
			uint8_t buf[65536];
			int rd;
			while ((rd = DChunk_Read(&rr, buf, sizeof(buf))) > 0)
				fwrite(buf, 1, (size_t)rd, out);
			if (DChunk_GetError(&rr) != DCHUNK_OK)
				printf("  [WARN] unpack reader: %s\n",
				       DChunk_ReaderErrorString(&rr));
			fclose(out);
			DChunk_ReaderClose(&rr);
		}
		fclose(f);
		a = read_file_all(legacy, &legacyLen);
		b = read_file_all(unpacked, &unpackedLen);
		CHECK(a && b && legacyLen == unpackedLen &&
		      memcmp(a, b, legacyLen) == 0,
		      "pack/unpack: chunk stream byte-identical to legacy demo");
		free(a); free(b);
	}
	return 0;
}

static int run_corruption_tests(const char *dir)
{
	char src[512], corrupt[512], badidx[512];
	dchunk_reader_t r, r2;
	dchunk_io_t io;
	FILE *f;
	uint32_t midPos, midChunk;
	long payloadOff;
	int rc;

	snprintf(src, sizeof(src), "%s/round.q3dc", dir);
	snprintf(corrupt, sizeof(corrupt), "%s/corrupt.q3dc", dir);
	snprintf(badidx, sizeof(badidx), "%s/badindex.q3dc", dir);

	/* Damage one compressed payload byte of a middle chunk. */
	if (copy_file(src, corrupt) != 0) return -1;
	f = fopen(src, "rb");
	DChunk_IoInitStdio(&io, f);
	if (DChunk_ReaderOpen(&r, &io) != DCHUNK_OK) {
		printf("  [FAIL] corrupt setup: open src\n"); return -1;
	}
	midPos = r.index.count / 2;
	midChunk = r.index.entries[midPos].chunkId;
	payloadOff = (long)(r.index.entries[midPos].offset +
	                    DCHUNK_CHUNK_HEADER_SIZE + 7);
	DChunk_ReaderClose(&r);
	fclose(f);

	f = fopen(corrupt, "r+b");
	if (!f) { perror("corrupt r+b"); return -1; }
	if (fseek(f, payloadOff, SEEK_SET) != 0) { perror("seek corrupt"); fclose(f); return -1; }
	{
		int c = fgetc(f);
		if (c < 0) { perror("fgetc corrupt"); fclose(f); return -1; }
		fseek(f, -1, SEEK_CUR);
		fputc(c ^ 0xff, f);
	}
	fclose(f);

	f = fopen(corrupt, "rb");
	DChunk_IoInitStdio(&io, f);
	rc = DChunk_ReaderOpen(&r2, &io);
	CHECK(rc == DCHUNK_OK, "corrupt: damaged chunk file opens via index");
	if (rc == DCHUNK_OK) {
		uint32_t pos = 0;
		find_entry_by_chunk(&r2.index, midChunk, &pos);
		rc = DChunk_SeekIndex(&r2, pos);
		CHECK(rc == DCHUNK_ERR_CORRUPT,
		      "corrupt: damaged chunk -> CORRUPT (rc=%d %s)",
		      rc, DChunk_ReaderErrorString(&r2));
		rc = DChunk_SeekFrame(&r2, r2.index.entries[pos].startFrame);
		CHECK(rc == DCHUNK_ERR_CORRUPT,
		      "corrupt: frame seek into damaged chunk -> CORRUPT (rc=%d)", rc);
		DChunk_ReaderClose(&r2);
	}
	fclose(f);

	/* Damage an index entry byte: index CRC fails -> scan recovery. */
	if (copy_file(src, badidx) != 0) return -1;
	{
		size_t flen = 0;
		uint8_t *data = read_file_all(badidx, &flen);
		if (data) {
			uint8_t *tr = data + flen - DCHUNK_TRAILER_SIZE;
			uint64_t idxOff = get_le64(tr + 8);
			data[idxOff + DCHUNK_INDEX_HEADER_SIZE + 10] ^= 0xFF;
			write_file_all(badidx, data, flen);
			free(data);
		}
	}
	f = fopen(badidx, "rb");
	DChunk_IoInitStdio(&io, f);
	rc = DChunk_ReaderOpen(&r2, &io);
	CHECK(rc == DCHUNK_OK && (r2.index.flags & DCHUNK_READER_RECOVERED),
	      "corrupt index: scan recovery (rc=%d flags=0x%x)", rc, r2.index.flags);
	if (rc == DCHUNK_OK) {
		CHECK(DChunk_SeekIndex(&r2, 0) == DCHUNK_OK,
		      "corrupt index: recovered prefix random-accessible");
		DChunk_ReaderClose(&r2);
	}
	fclose(f);
	return 0;
}

static int run_missing_and_truncated(const char *dir)
{
	char src[512], missing[512], partial[512], headpartial[512];
	dchunk_reader_t r, r2;
	dchunk_io_t io;
	FILE *f;
	int rc;

	snprintf(src, sizeof(src), "%s/round.q3dc", dir);
	snprintf(missing, sizeof(missing), "%s/missing.q3dc", dir);
	snprintf(partial, sizeof(partial), "%s/partial.q3dc", dir);
	snprintf(headpartial, sizeof(headpartial), "%s/headpartial.q3dc", dir);

	/* Missing block: a valid index whose middle entry points 64 GiB out. */
	if (copy_file(src, missing) != 0) return -1;
	{
		size_t flen = 0;
		uint8_t *data = read_file_all(missing, &flen);
		if (!data) return -1;
		uint8_t *tr = data + flen - DCHUNK_TRAILER_SIZE;
		uint64_t idxOff = get_le64(tr + 8);
		uint32_t idxSize = get_le32(tr + 16);
		uint32_t entrySize = get_le16(data + idxOff + 6);
		uint32_t count = get_le32(data + idxOff + 8);
		uint32_t mid = count / 2;
		uint8_t *entry = data + idxOff + DCHUNK_INDEX_HEADER_SIZE +
		                 (size_t)mid * entrySize;
		put_le64(entry + 0, 0x0000001000000000ULL);
		put_le32(data + idxOff + 12,
		         DChunk_Crc32(data + idxOff + DCHUNK_INDEX_HEADER_SIZE,
		                      idxSize - DCHUNK_INDEX_HEADER_SIZE));
		write_file_all(missing, data, flen);
		free(data);
	}
	f = fopen(missing, "rb");
	DChunk_IoInitStdio(&io, f);
	rc = DChunk_ReaderOpen(&r2, &io);
	CHECK(rc == DCHUNK_OK, "missing: file with bogus index offset opens");
	if (rc == DCHUNK_OK) {
		uint32_t pos = 0;
		uint32_t targetChunk = r2.index.entries[r2.index.count / 2].chunkId;
		find_entry_by_chunk(&r2.index, targetChunk, &pos);
		rc = DChunk_SeekIndex(&r2, pos);
		CHECK(rc == DCHUNK_ERR_MISSING,
		      "missing: absent chunk -> MISSING (rc=%d %s)",
		      rc, DChunk_ReaderErrorString(&r2));
		rc = DChunk_SeekFrame(&r2, r2.index.entries[pos].startFrame);
		CHECK(rc == DCHUNK_ERR_MISSING,
		      "missing: frame seek -> MISSING (rc=%d)", rc);
		DChunk_ReaderClose(&r2);
	}
	fclose(f);

	/* Incomplete last chunk: cut the final payload in half, dropping
	   index and trailer; scan recovery must expose the complete prefix
	   and flag the partial tail. */
	f = fopen(src, "rb");
	DChunk_IoInitStdio(&io, f);
	if (DChunk_ReaderOpen(&r, &io) != DCHUNK_OK) {
		printf("  [FAIL] trunc setup open\n"); return -1;
	}
	{
		const dchunk_index_entry_t *last =
			&r.index.entries[r.index.count - 1];
		off_t cutPayload = (off_t)(last->offset + DCHUNK_CHUNK_HEADER_SIZE +
		                           last->compressedSize / 2);
		off_t cutHeader = (off_t)(last->offset + 10);
		uint32_t expectedComplete = r.index.count - 1;
		DChunk_ReaderClose(&r);
		fclose(f);

		if (copy_file(src, partial) != 0) return -1;
		if (truncate(partial, cutPayload) != 0) { perror("truncate partial"); return -1; }
		f = fopen(partial, "rb");
		DChunk_IoInitStdio(&io, f);
		rc = DChunk_ReaderOpen(&r2, &io);
		CHECK(rc == DCHUNK_OK, "partial payload: truncated file opens via scan");
		if (rc == DCHUNK_OK) {
			CHECK(r2.index.flags & DCHUNK_READER_RECOVERED,
			      "partial payload: recovery flag (flags=0x%x)", r2.index.flags);
			CHECK(r2.index.flags & DCHUNK_READER_LAST_INCOMPLETE,
			      "partial payload: last chunk incomplete (flags=0x%x)",
			      r2.index.flags);
			CHECK(r2.index.count == expectedComplete,
			      "partial payload: %u complete chunks (got %u)",
			      expectedComplete, r2.index.count);
			CHECK(DChunk_SeekIndex(&r2, 0) == DCHUNK_OK &&
			      DChunk_SeekFrame(&r2, 1000) == DCHUNK_OK,
			      "partial payload: complete prefix seekable");
			DChunk_ReaderClose(&r2);
		}
		fclose(f);

		if (copy_file(src, headpartial) != 0) return -1;
		if (truncate(headpartial, cutHeader) != 0) { perror("truncate head"); return -1; }
		f = fopen(headpartial, "rb");
		DChunk_IoInitStdio(&io, f);
		rc = DChunk_ReaderOpen(&r2, &io);
		CHECK(rc == DCHUNK_OK &&
		      (r2.index.flags & DCHUNK_READER_LAST_INCOMPLETE) &&
		      r2.index.count == expectedComplete,
		      "partial header: incomplete last chunk detected (rc=%d count=%u flags=0x%x)",
		      rc, r2.index.count, r2.index.flags);
		if (rc == DCHUNK_OK)
			DChunk_ReaderClose(&r2);
		fclose(f);
	}
	return 0;
}

static int run_version_tests(const char *dir)
{
	char future[512], minimal[512];
	dchunk_reader_t r;
	dchunk_io_t io;
	FILE *f;
	int rc;

	snprintf(future, sizeof(future), "%s/future_v2.q3dc", dir);
	snprintf(minimal, sizeof(minimal), "%s/minimal_v1.q3dc", dir);

	CHECK(build_variant_fixture(future, 1) == 0, "version: build future-v2 fixture");
	CHECK(build_variant_fixture(minimal, 0) == 0, "version: build minimal-v1 fixture");

	f = fopen(future, "rb");
	DChunk_IoInitStdio(&io, f);
	rc = DChunk_ReaderOpen(&r, &io);
	CHECK(rc == DCHUNK_OK, "version: future file with added fields readable (rc=%d %s)",
	      rc, rc ? DChunk_ReaderErrorString(&r) : "");
	if (rc == DCHUNK_OK) {
		CHECK(r.index.flags & DCHUNK_READER_FUTURE_VERSION,
		      "version: future flag reported (flags=0x%x)", r.index.flags);
		CHECK(r.index.entrySize == 64,
		      "version: 64-byte stride with extra fields honored (%u)",
		      r.index.entrySize);
		CHECK(strcmp(r.info.game, "modX") == 0,
		      "version: known TLV still parsed (%s)", r.info.game);
		CHECK(DChunk_SeekFrame(&r, 5010) == DCHUNK_OK,
		      "version: seek across extended index works");
		{
			uint8_t hb[8];
			CHECK(reader_read_exact(&r, hb, 8) == 0 && get_le32(hb) == 5010,
			      "version: future fixture lands on frame 5010 (seq=%u)",
			      get_le32(hb));
		}
		DChunk_ReaderClose(&r);
	}
	fclose(f);

	f = fopen(minimal, "rb");
	DChunk_IoInitStdio(&io, f);
	rc = DChunk_ReaderOpen(&r, &io);
	CHECK(rc == DCHUNK_OK, "version: minimal file with removed fields readable (rc=%d %s)",
	      rc, rc ? DChunk_ReaderErrorString(&r) : "");
	if (rc == DCHUNK_OK) {
		CHECK(r.index.entrySize == DCHUNK_INDEX_ENTRY_BASE_SIZE,
		      "version: 44-byte base-only stride accepted (%u)",
		      r.index.entrySize);
		CHECK(DChunk_SeekFrame(&r, 5000) == DCHUNK_OK,
		      "version: seek on stripped index works");
		DChunk_ReaderClose(&r);
	}
	fclose(f);
	return 0;
}

static int cmd_selftest(void)
{
	char dir[] = "/tmp/dchunk_selftest_XXXXXX";
	if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
	printf("DCHUNK selftest in %s\n", dir);

	run_roundtrip(dir);
	run_corruption_tests(dir);
	run_missing_and_truncated(dir);
	run_version_tests(dir);

	if (g_failures == 0)
		printf("SELFTEST OK: all boundary and round-trip checks passed\n");
	else
		printf("SELFTEST FAILED: %d check(s) failed\n", g_failures);
	return g_failures ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* gen / perf / info / verify / seek / pack / unpack                   */
/* ------------------------------------------------------------------ */

static int cmd_gen(const char *path, uint32_t mb)
{
	FILE *f = fopen(path, "wb");
	dchunk_writer_t w;
	dchunk_io_t io;
	dchunk_writer_params_t wp;
	uint8_t payload[4096];
	rng_t rng;
	uint32_t seq = 1;
	uint64_t targetBytes = (uint64_t)mb * 1024u * 1024u;
	double startMs = now_ms();

	if (!f) { perror(path); return 1; }
	DChunk_IoInitStdio(&io, f);
	memset(&wp, 0, sizeof(wp));
	wp.targetChunkBytes = DCHUNK_DEFAULT_CHUNK_BYTES; /* 1 MiB raw */
	wp.compMethod = DCHUNK_COMP_ZLIB;
	wp.compLevel = 6;
	wp.protocol = 71;
	wp.generator = "dchunk_tool-gen";
	if (DChunk_WriterInit(&w, &io, &wp) != DCHUNK_OK) {
		printf("WriterInit failed: %s\n", w.errMsg); return 1;
	}
	rng.s = 0x12345678u;
	while ((uint64_t)w.io.tell(w.io.ctx) < targetBytes) {
		uint32_t k;
		const uint32_t plen = sizeof(payload);
		put_le32(payload + 0, PAYLOAD_MAGIC);
		put_le32(payload + 4, seq);
		put_le32(payload + 8, 0x12345678u);
		put_le32(payload + 12, plen);
		for (k = 16; k < plen; k++)
			payload[k] = (uint8_t)(rng_next(&rng) >> 24);
		if (DChunk_WriteRecord(&w, seq, payload, plen) != DCHUNK_OK) {
			printf("write failed at seq %u: %s\n", seq, w.errMsg);
			return 1;
		}
		seq++;
	}
	{
		uint8_t term[8] = { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff };
		DChunk_WriteRaw(&w, term, sizeof(term));
	}
	if (DChunk_Finish(&w) != DCHUNK_OK) {
		printf("finish failed: %s\n", w.errMsg); return 1;
	}
	DChunk_WriterFree(&w);
	fclose(f);
	{
		struct stat st;
		if (stat(path, &st) == 0)
			printf("generated %s: %lld bytes (%.1f MiB), %u records, %.1fs\n",
			       path, (long long)st.st_size,
			       st.st_size / 1048576.0, seq - 1,
			       (now_ms() - startMs) / 1000.0);
	}
	return 0;
}

static int cmd_perf(const char *path, uint32_t iters)
{
	FILE *f = fopen(path, "rb");
	dchunk_reader_t r;
	dchunk_io_t io;
	double openMs, maxMs = 0, sum = 0;
	double *times;
	uint32_t i;
	rng_t rng;

	if (!f) { perror(path); return 1; }
	DChunk_IoInitStdio(&io, f);
	if (iters == 0) {
		printf("perf: iters must be > 0\n");
		fclose(f);
		return 2;
	}
	{
		double t0 = now_ms();
		if (DChunk_ReaderOpen(&r, &io) != DCHUNK_OK) {
			printf("open failed: %s\n", DChunk_ReaderErrorString(&r));
			return 1;
		}
		openMs = now_ms() - t0;
	}
	printf("PERF file=%s size=%llu chunks=%u open_index_ms=%.3f\n",
	       path, (unsigned long long)r.fileSize, r.index.count, openMs);

	times = (double *)malloc(sizeof(double) * (iters ? iters : 1));
	rng.s = 0xABCDEFu;
	for (i = 0; i < 5; i++) {
		uint32_t j = rng_next(&rng) % r.index.count;
		DChunk_SeekFrame(&r, r.index.entries[j].startFrame);
	}
	for (i = 0; i < iters; i++) {
		uint32_t j = rng_next(&rng) % r.index.count;
		uint32_t frame = r.index.entries[j].startFrame;
		double t0 = now_ms();
		int rc = DChunk_SeekFrame(&r, frame);
		double dt = now_ms() - t0;
		if (rc != DCHUNK_OK) {
			printf("PERF seek failed at chunk %u frame %u: rc=%d %s\n",
			       j, frame, rc, DChunk_ReaderErrorString(&r));
			return 1;
		}
		times[i] = dt;
		sum += dt;
		if (dt > maxMs) maxMs = dt;
	}
	/* insertion-ish sort for p95 (iters is a few hundred) */
	for (i = 1; i < iters; i++) {
		double key = times[i];
		int32_t k = (int32_t)i - 1;
		while (k >= 0 && times[k] > key) { times[k + 1] = times[k]; k--; }
		times[k + 1] = key;
	}
	{
		double p95 = times[(uint32_t)((uint64_t)iters * 95 / 100)];
		printf("PERF seek_iters=%u avg_ms=%.3f p95_ms=%.3f max_ms=%.3f gate_200ms=%s\n",
		       iters, sum / (iters ? iters : 1), p95, maxMs,
		       maxMs <= 200.0 ? "PASS" : "FAIL");
		printf("PERF chunks_loaded=%llu seeks=%llu\n",
		       (unsigned long long)r.statChunksLoaded,
		       (unsigned long long)r.statSeeks);
		free(times);
		DChunk_ReaderClose(&r);
		fclose(f);
		return maxMs <= 200.0 ? 0 : 2;
	}
}

static int cmd_info(const char *path)
{
	FILE *f = fopen(path, "rb");
	dchunk_reader_t r;
	dchunk_io_t io;
	uint32_t i;
	if (!f) { perror(path); return 1; }
	DChunk_IoInitStdio(&io, f);
	if (DChunk_ReaderOpen(&r, &io) != DCHUNK_OK) {
		printf("open failed: %s\n", DChunk_ReaderErrorString(&r)); return 1;
	}
	printf("file: %s (%llu bytes)\n", path, (unsigned long long)r.fileSize);
	printf("formatVersion=%u headerSize=%u protocol=%u targetChunk=%u method=%u level=%u tlv=%u\n",
	       r.info.formatVersion, r.info.headerSize, r.info.protocol,
	       r.info.targetChunkBytes, r.info.compMethod, r.info.compLevel,
	       r.info.tlvLength);
	if (r.info.game[0]) printf("game=%s\n", r.info.game);
	if (r.info.generator[0]) printf("generator=%s\n", r.info.generator);
	printf("index: version=%u stride=%u entries=%u offset=%llu size=%u flags=0x%x\n",
	       r.index.version, r.index.entrySize, r.index.count,
	       (unsigned long long)r.index.indexOffset, r.index.indexSize,
	       r.index.flags);
	for (i = 0; i < r.index.count && i < 12; i++) {
		const dchunk_index_entry_t *e = &r.index.entries[i];
		printf("  [%u] id=%u off=%llu frame=%u raw=%u comp=%u m=%u l=%u crc=%08x\n",
		       i, e->chunkId, (unsigned long long)e->offset, e->startFrame,
		       e->uncompressedSize, e->compressedSize, e->compMethod,
		       e->compLevel, e->crc32);
	}
	if (r.index.count > 12)
		printf("  ... (%u more entries)\n", r.index.count - 12);
	DChunk_ReaderClose(&r);
	fclose(f);
	return 0;
}

static int cmd_verify(const char *path)
{
	FILE *f = fopen(path, "rb");
	dchunk_reader_t r;
	dchunk_io_t io;
	uint32_t records = 0;
	uint32_t minSeq = UINT32_MAX, maxSeq = 0;
	uint8_t hdr[8];
	if (!f) { perror(path); return 1; }
	DChunk_IoInitStdio(&io, f);
	if (DChunk_ReaderOpen(&r, &io) != DCHUNK_OK) {
		printf("open failed: %s\n", DChunk_ReaderErrorString(&r)); return 1;
	}
	for (;;) {
		uint32_t seq, len;
		if (reader_read_exact(&r, hdr, 8) != 0) {
			printf("verify: end/error at record %u: %s\n",
			       records, DChunk_ReaderErrorString(&r));
			DChunk_ReaderClose(&r); fclose(f); return 1;
		}
		seq = get_le32(hdr);
		len = get_le32(hdr + 4);
		if (seq == 0xffffffffu && len == 0xffffffffu)
			break;
		if (len > DCHUNK_MAX_RECORD_BYTES) {
			printf("verify: record %u length %u insane\n", records, len);
			DChunk_ReaderClose(&r); fclose(f); return 1;
		}
		{
			uint8_t *tmp = (uint8_t *)malloc(len ? len : 1);
			if (reader_read_exact(&r, tmp, len) != 0) {
				printf("verify: payload short at record %u: %s\n",
				       records, DChunk_ReaderErrorString(&r));
				free(tmp); DChunk_ReaderClose(&r); fclose(f); return 1;
			}
			free(tmp);
		}
		if (seq < minSeq) minSeq = seq;
		if (seq > maxSeq) maxSeq = seq;
		records++;
	}
	printf("VERIFY ok: records=%u seqRange=%u..%u chunks=%u flags=0x%x\n",
	       records, minSeq, maxSeq, r.index.count, r.index.flags);
	DChunk_ReaderClose(&r);
	fclose(f);
	return 0;
}

static int cmd_seek(const char *path, uint32_t frame)
{
	FILE *f = fopen(path, "rb");
	dchunk_reader_t r;
	dchunk_io_t io;
	double t0, dt;
	uint8_t hdr[8], preview[16];
	uint32_t seq, len;
	if (!f) { perror(path); return 1; }
	DChunk_IoInitStdio(&io, f);
	if (DChunk_ReaderOpen(&r, &io) != DCHUNK_OK) {
		printf("open failed: %s\n", DChunk_ReaderErrorString(&r)); return 1;
	}
	t0 = now_ms();
	{
		int rc = DChunk_SeekFrame(&r, frame);
		dt = now_ms() - t0;
		if (rc != DCHUNK_OK) {
			printf("seek %u failed rc=%d: %s (%.3f ms)\n", frame, rc,
			       DChunk_ReaderErrorString(&r), dt);
			DChunk_ReaderClose(&r); fclose(f); return 1;
		}
	}
	if (reader_read_exact(&r, hdr, 8) != 0) {
		printf("seek: read header failed\n");
		DChunk_ReaderClose(&r); fclose(f); return 1;
	}
	seq = get_le32(hdr);
	len = get_le32(hdr + 4);
	printf("seek target=%u landedSeq=%u recLen=%u seek_ms=%.3f\n",
	       frame, seq, len, dt);
	if (len) {
		uint32_t n = len < sizeof(preview) ? len : sizeof(preview);
		if (reader_read_exact(&r, preview, n) == 0) {
			uint32_t k;
			printf("preview:");
			for (k = 0; k < n; k++) printf(" %02x", preview[k]);
			printf("\n");
		}
	}
	DChunk_ReaderClose(&r);
	fclose(f);
	return dt <= 200.0 ? 0 : 2;
}

static int cmd_pack(const char *legacyPath, const char *outPath)
{
	FILE *in = fopen(legacyPath, "rb");
	FILE *out;
	dchunk_writer_t w;
	dchunk_io_t io;
	dchunk_writer_params_t wp;
	uint8_t hdr[8];
	uint8_t *payload = NULL;
	uint32_t cap = 0, records = 0;
	if (!in) { perror(legacyPath); return 1; }
	out = fopen(outPath, "wb");
	if (!out) { perror(outPath); fclose(in); return 1; }
	DChunk_IoInitStdio(&io, out);
	memset(&wp, 0, sizeof(wp));
	wp.targetChunkBytes = DCHUNK_DEFAULT_CHUNK_BYTES;
	wp.compMethod = DCHUNK_COMP_ZLIB;
	wp.compLevel = 6;
	if (DChunk_WriterInit(&w, &io, &wp) != DCHUNK_OK) {
		printf("WriterInit: %s\n", w.errMsg); return 1;
	}
	for (;;) {
		size_t rd = fread(hdr, 1, 8, in);
		uint32_t seq, len;
		if (rd != 8) break;
		seq = get_le32(hdr);
		len = get_le32(hdr + 4);
		if (seq == 0xffffffffu && len == 0xffffffffu) {
			uint8_t term[8] = { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff };
			DChunk_WriteRaw(&w, term, 8);
			break;
		}
		if (len > DCHUNK_MAX_RECORD_BYTES) {
			printf("pack: insane record len %u\n", len); return 1;
		}
		if (len > cap) {
			cap = len + 1;
			free(payload);
			payload = (uint8_t *)malloc(cap);
			if (!payload) return 1;
		}
		if (len && fread(payload, 1, len, in) != len) {
			printf("pack: short payload\n"); return 1;
		}
		if (DChunk_WriteRecord(&w, seq,
		                       payload ? payload : (const uint8_t *)"",
		                       len) != DCHUNK_OK) {
			printf("pack write: %s\n", w.errMsg); return 1;
		}
		records++;
	}
	free(payload);
	if (DChunk_Finish(&w) != DCHUNK_OK) {
		printf("finish: %s\n", w.errMsg); return 1;
	}
	DChunk_WriterFree(&w);
	fclose(in);
	if (fclose(out) != 0) { perror("out close"); return 1; }
	printf("packed %u records -> %s\n", records, outPath);
	return 0;
}

static int cmd_unpack(const char *inPath, const char *outPath)
{
	FILE *in = fopen(inPath, "rb");
	FILE *out;
	dchunk_reader_t r;
	dchunk_io_t io;
	uint8_t buf[65536];
	int rd;
	if (!in) { perror(inPath); return 1; }
	DChunk_IoInitStdio(&io, in);
	if (DChunk_ReaderOpen(&r, &io) != DCHUNK_OK) {
		printf("open: %s\n", DChunk_ReaderErrorString(&r)); return 1;
	}
	out = fopen(outPath, "wb");
	if (!out) { perror(outPath); return 1; }
	while ((rd = DChunk_Read(&r, buf, sizeof(buf))) > 0)
		fwrite(buf, 1, (size_t)rd, out);
	if (DChunk_GetError(&r) != DCHUNK_OK)
		printf("unpack warning: %s\n", DChunk_ReaderErrorString(&r));
	DChunk_ReaderClose(&r);
	fclose(in);
	if (fclose(out) != 0) { perror("out close"); return 1; }
	printf("unpacked -> %s\n", outPath);
	return 0;
}

static void usage(void)
{
	printf("usage: dchunk_tool <selftest|gen|perf|info|verify|seek|pack|unpack> ...\n");
}

int main(int argc, char **argv)
{
	if (argc < 2) { usage(); return 2; }
	if (!strcmp(argv[1], "selftest"))
		return cmd_selftest();
	if (!strcmp(argv[1], "gen") && argc >= 4)
		return cmd_gen(argv[2], (uint32_t)strtoul(argv[3], NULL, 10));
	if (!strcmp(argv[1], "perf") && argc >= 3)
		return cmd_perf(argv[2], argc >= 4 ? (uint32_t)strtoul(argv[3], NULL, 10) : 200);
	if (!strcmp(argv[1], "info") && argc >= 3)
		return cmd_info(argv[2]);
	if (!strcmp(argv[1], "verify") && argc >= 3)
		return cmd_verify(argv[2]);
	if (!strcmp(argv[1], "seek") && argc >= 4)
		return cmd_seek(argv[2], (uint32_t)strtoul(argv[3], NULL, 10));
	if (!strcmp(argv[1], "pack") && argc >= 4)
		return cmd_pack(argv[2], argv[3]);
	if (!strcmp(argv[1], "unpack") && argc >= 4)
		return cmd_unpack(argv[2], argv[3]);
	usage();
	return 2;
}
