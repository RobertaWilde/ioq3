/*
===========================================================================

demo_chunk.c -- chunked compressed versioned demo container (DCHUNK)

See demo_chunk.h for the format overview and the on-disk layout.

===========================================================================
*/

#include "demo_chunk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <zlib.h>

/* IO origin codes, matching stdio SEEK_SET/CUR/END values. */
#define DC_SEEK_SET 0
#define DC_SEEK_CUR 1
#define DC_SEEK_END 2

/* -------------------------------------------------------------------------
** little-endian encode/decode
** ------------------------------------------------------------------------- */

static void dc_put_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void dc_put_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void dc_put_u64(uint8_t *p, uint64_t v)
{
	dc_put_u32(p + 0, (uint32_t)(v & 0xffffffffu));
	dc_put_u32(p + 4, (uint32_t)((v >> 32) & 0xffffffffu));
}

static uint16_t dc_get_u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t dc_get_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t dc_get_u64(const uint8_t *p)
{
	return (uint64_t)dc_get_u32(p) | ((uint64_t)dc_get_u32(p + 4) << 32);
}

/* -------------------------------------------------------------------------
** CRC-32 (same polynomial as zlib/PNG)
** ------------------------------------------------------------------------- */

static uint32_t dc_crc_table[256];
static int dc_crc_table_ready = 0;

static void dc_crc_init(void)
{
	uint32_t i, j, c;

	if (dc_crc_table_ready)
		return;
	for (i = 0; i < 256; i++) {
		c = i;
		for (j = 0; j < 8; j++)
			c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
		dc_crc_table[i] = c;
	}
	dc_crc_table_ready = 1;
}

uint32_t DChunk_Crc32(const void *data, uint32_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xffffffffu;
	uint32_t i;

	dc_crc_init();
	for (i = 0; i < len; i++)
		crc = dc_crc_table[(crc ^ p[i]) & 0xffu] ^ (crc >> 8);
	return crc ^ 0xffffffffu;
}

/* -------------------------------------------------------------------------
** error helpers
** ------------------------------------------------------------------------- */

const char *DChunk_ErrorString(int code)
{
	switch (code) {
	case DCHUNK_OK:              return "ok";
	case DCHUNK_ERR_IO:          return "io error";
	case DCHUNK_ERR_MAGIC:       return "not a DCHUNK demo";
	case DCHUNK_ERR_VERSION:     return "unsupported format version";
	case DCHUNK_ERR_CORRUPT:     return "chunk corrupt (checksum/decompress)";
	case DCHUNK_ERR_MISSING:     return "chunk missing";
	case DCHUNK_ERR_TRUNCATED:   return "file truncated";
	case DCHUNK_ERR_FORMAT:      return "invalid container layout";
	case DCHUNK_ERR_PARAM:       return "invalid parameter";
	case DCHUNK_ERR_NOMEM:       return "out of memory";
	case DCHUNK_ERR_UNSUPPORTED: return "unsupported compression";
	default:                     return "unknown DCHUNK error";
	}
}

static void dc_set_error(char *msg, size_t msgSize, int code, const char *detail)
{
	if (!msg || msgSize == 0)
		return;
	if (detail && detail[0])
		snprintf(msg, msgSize, "%s: %s", DChunk_ErrorString(code), detail);
	else
		strncpy(msg, DChunk_ErrorString(code), msgSize - 1);
	msg[msgSize - 1] = '\0';
}

int DChunk_GetError(const dchunk_reader_t *r)
{
	return r ? r->lastError : DCHUNK_ERR_PARAM;
}

const char *DChunk_ReaderErrorString(const dchunk_reader_t *r)
{
	if (!r)
		return DChunk_ErrorString(DCHUNK_ERR_PARAM);
	if (r->lastError == DCHUNK_OK)
		return "ok";
	if (r->errMsg[0])
		return r->errMsg;
	return DChunk_ErrorString(r->lastError);
}

int DChunk_IsMagic(const void *first4Bytes)
{
	return first4Bytes && memcmp(first4Bytes, DCHUNK_FILE_MAGIC, 4) == 0;
}

/* -------------------------------------------------------------------------
** IO helpers
** ------------------------------------------------------------------------- */

static int dc_io_read(const dchunk_io_t *io, void *buf, size_t len)
{
	uint8_t *p = (uint8_t *)buf;
	size_t done = 0;

	while (done < len) {
		int n = io->read(io->ctx, p + done, len - done);
		if (n < 0)
			return -1;
		if (n == 0)
			break;
		done += (size_t)n;
	}
	return (int)done;
}

static int dc_io_write_all(const dchunk_io_t *io, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t done = 0;

	while (done < len) {
		int n = io->write(io->ctx, p + done, len - done);
		if (n < 0)
			return DCHUNK_ERR_IO;
		if (n == 0)
			return DCHUNK_ERR_IO;
		done += (size_t)n;
	}
	return DCHUNK_OK;
}

static long dc_io_size(const dchunk_io_t *io)
{
	long end = io->seek(io->ctx, 0, DC_SEEK_END);
	if (end < 0)
		return -1;
	if (io->seek(io->ctx, 0, DC_SEEK_SET) < 0)
		return -1;
	return end;
}

/* ---- stdio adapter (standalone tools/tests) ---- */

static int dc_stdio_read(void *ctx, void *buf, size_t len)
{
	return (int)fread(buf, 1, len, (FILE *)ctx);
}

static int dc_stdio_write(void *ctx, const void *buf, size_t len)
{
	return (int)fwrite(buf, 1, len, (FILE *)ctx);
}

static long dc_stdio_seek(void *ctx, long offset, int origin)
{
	int stdioOrigin;

	switch (origin) {
	case DC_SEEK_CUR: stdioOrigin = SEEK_CUR; break;
	case DC_SEEK_END: stdioOrigin = SEEK_END; break;
	case DC_SEEK_SET:
	default:          stdioOrigin = SEEK_SET; break;
	}
	if (fseek((FILE *)ctx, offset, stdioOrigin) != 0)
		return -1;
	return ftell((FILE *)ctx);
}

static long dc_stdio_tell(void *ctx)
{
	return ftell((FILE *)ctx);
}

int DChunk_IoInitStdio(dchunk_io_t *io, void *file)
{
	if (!io || !file)
		return DCHUNK_ERR_PARAM;
	memset(io, 0, sizeof(*io));
	io->ctx = file;
	io->read = dc_stdio_read;
	io->write = dc_stdio_write;
	io->seek = dc_stdio_seek;
	io->tell = dc_stdio_tell;
	return DCHUNK_OK;
}

/* -------------------------------------------------------------------------
** small dynamic buffer helpers
** ------------------------------------------------------------------------- */

static uint8_t *dc_realloc(uint8_t *p, uint32_t *cap, uint32_t need)
{
	uint32_t newCap;
	uint8_t *np;

	if (need <= *cap)
		return p;
	newCap = *cap ? *cap : 4096;
	while (newCap < need) {
		if (newCap > (UINT32_MAX / 2)) {
			*cap = 0;
			return NULL;
		}
		newCap *= 2;
	}
	np = (uint8_t *)realloc(p, newCap);
	if (!np)
		return NULL;
	*cap = newCap;
	return np;
}

static int dc_append_tlv(uint8_t **tlv, uint32_t *len, uint32_t *cap,
                         uint16_t tag, const void *value, uint16_t valueLen)
{
	uint32_t need = *len + 4u + valueLen;
	uint8_t *p;

	if (need > DCHUNK_MAX_HEADER_SIZE)
		return DCHUNK_ERR_PARAM;
	p = dc_realloc(*tlv, cap, need);
	if (!p)
		return DCHUNK_ERR_NOMEM;
	*tlv = p;
	dc_put_u16(p + *len, tag);
	dc_put_u16(p + *len + 2, valueLen);
	memcpy(p + *len + 4, value, valueLen);
	*len = need;
	return DCHUNK_OK;
}

/* -------------------------------------------------------------------------
** writer
** ------------------------------------------------------------------------- */

static int dc_writer_set_error(dchunk_writer_t *w, int code, const char *detail)
{
	w->lastError = code;
	dc_set_error(w->errMsg, sizeof(w->errMsg), code, detail);
	return code;
}

static int dc_writer_add_entry(dchunk_writer_t *w,
                               const dchunk_index_entry_t *entry)
{
	dchunk_index_entry_t *ne;

	if (w->entryCount >= w->entryCap) {
		uint32_t newCap = w->entryCap ? w->entryCap * 2 : 256;
		if (newCap > DCHUNK_MAX_ENTRIES)
			return dc_writer_set_error(w, DCHUNK_ERR_PARAM, "too many chunks");
		ne = (dchunk_index_entry_t *)realloc(w->entries,
		                     newCap * sizeof(*w->entries));
		if (!ne)
			return dc_writer_set_error(w, DCHUNK_ERR_NOMEM, NULL);
		w->entries = ne;
		w->entryCap = newCap;
	}
	w->entries[w->entryCount++] = *entry;
	return DCHUNK_OK;
}

static int dc_writer_compress(dchunk_writer_t *w)
{
	if (w->params.compMethod == DCHUNK_COMP_NONE) {
		w->comp = dc_realloc(w->comp, &w->compCap, w->rawLen);
		if (!w->comp)
			return dc_writer_set_error(w, DCHUNK_ERR_NOMEM, NULL);
		memcpy(w->comp, w->raw, w->rawLen);
		w->compUsed = w->rawLen;
		return DCHUNK_OK;
	}

	if (w->params.compMethod != DCHUNK_COMP_ZLIB)
		return dc_writer_set_error(w, DCHUNK_ERR_UNSUPPORTED,
		                            "unknown compression method");

	{
		uLong bound = compressBound(w->rawLen);
		uLong outLen;
		int zr;

		w->comp = dc_realloc(w->comp, &w->compCap, (uint32_t)bound + 16);
		if (!w->comp)
			return dc_writer_set_error(w, DCHUNK_ERR_NOMEM, NULL);
		outLen = w->compCap;
		zr = compress2(w->comp, &outLen, w->raw, w->rawLen,
		                (int)w->params.compLevel);
		if (zr != Z_OK)
			return dc_writer_set_error(w, DCHUNK_ERR_IO,
			                            zError(zr));
		w->compUsed = (uint32_t)outLen;
	}
	return DCHUNK_OK;
}

int DChunk_FlushChunk(dchunk_writer_t *w)
{
	uint8_t ch[DCHUNK_CHUNK_HEADER_SIZE];
	dchunk_index_entry_t entry;
	long offset;
	uint32_t payloadLen;
	uint32_t crc;
	int rc;

	if (!w)
		return DCHUNK_ERR_PARAM;
	if (w->rawLen == 0)
		return DCHUNK_OK;

	rc = dc_writer_compress(w);
	if (rc != DCHUNK_OK)
		return rc;

	if (w->params.compMethod == DCHUNK_COMP_NONE)
		payloadLen = w->rawLen;
	else
		payloadLen = w->compUsed;
	crc = DChunk_Crc32(w->raw, w->rawLen);

	offset = w->io.tell(w->io.ctx);
	if (offset < 0)
		return dc_writer_set_error(w, DCHUNK_ERR_IO, "tell failed");

	memset(ch, 0, sizeof(ch));
	memcpy(ch + 0, DCHUNK_CHUNK_MAGIC, 4);
	dc_put_u32(ch + 4, w->chunkId);
	dc_put_u32(ch + 8, 0); /* flags */
	dc_put_u32(ch + 12, w->haveStartFrame ? w->chunkStartFrame : 0);
	dc_put_u32(ch + 16, w->rawLen);
	dc_put_u32(ch + 20, payloadLen);
	dc_put_u16(ch + 24, w->params.compMethod);
	dc_put_u16(ch + 26, w->params.compLevel);
	dc_put_u32(ch + 28, crc);

	rc = dc_io_write_all(&w->io, ch, sizeof(ch));
	if (rc != DCHUNK_OK)
		return dc_writer_set_error(w, rc, "write chunk header failed");
	rc = dc_io_write_all(&w->io, w->comp, payloadLen);
	if (rc != DCHUNK_OK)
		return dc_writer_set_error(w, rc, "write chunk payload failed");

	memset(&entry, 0, sizeof(entry));
	entry.offset = (uint64_t)offset;
	entry.chunkId = w->chunkId;
	entry.startFrame = w->haveStartFrame ? w->chunkStartFrame : 0;
	entry.uncompressedSize = w->rawLen;
	entry.compressedSize = payloadLen;
	entry.compMethod = w->params.compMethod;
	entry.compLevel = w->params.compLevel;
	entry.crc32 = crc;
	entry.flags = 0;
	rc = dc_writer_add_entry(w, &entry);
	if (rc != DCHUNK_OK)
		return rc;

	w->chunkId++;
	w->rawLen = 0;
	w->haveStartFrame = 0;
	return DCHUNK_OK;
}

int DChunk_WriterInit(dchunk_writer_t *w, const dchunk_io_t *io,
                      const dchunk_writer_params_t *params)
{
	dchunk_writer_params_t p;
	uint8_t header[DCHUNK_FILE_HEADER_FIXED_SIZE];
	uint8_t *tlv = NULL;
	uint8_t *fullHeader = NULL;
	uint32_t tlvLen = 0, tlvCap = 0;
	uint32_t headerSize;
	uint32_t headerCrc;
	int rc;

	if (!w || !io || !io->write || !io->seek || !io->tell)
		return DCHUNK_ERR_PARAM;

	memset(w, 0, sizeof(*w));
	w->io = *io;

	if (params)
		p = *params;
	else
		memset(&p, 0, sizeof(p));

	if (p.targetChunkBytes == 0)
		p.targetChunkBytes = DCHUNK_DEFAULT_CHUNK_BYTES;
	if (p.targetChunkBytes < DCHUNK_MIN_CHUNK_BYTES)
		p.targetChunkBytes = DCHUNK_MIN_CHUNK_BYTES;
	if (p.targetChunkBytes > DCHUNK_MAX_CHUNK_BYTES)
		p.targetChunkBytes = DCHUNK_MAX_CHUNK_BYTES;
	if (p.compMethod == 0)
		p.compMethod = DCHUNK_COMP_ZLIB;
	if (p.compMethod != DCHUNK_COMP_ZLIB &&
	    p.compMethod != DCHUNK_COMP_NONE)
		return DCHUNK_ERR_PARAM;
	if (p.compLevel > 9)
		p.compLevel = 9;
	w->params = p;

	w->rawCap = p.targetChunkBytes;
	w->raw = (uint8_t *)malloc(w->rawCap);
	if (!w->raw)
		return DCHUNK_ERR_NOMEM;

	/* build extensible TLV area */
	if (p.game && p.game[0]) {
		uint16_t l = (uint16_t)strlen(p.game);
		if (l > 255) l = 255;
		rc = dc_append_tlv(&tlv, &tlvLen, &tlvCap, DCHUNK_TLV_GAME,
		                   p.game, l);
		if (rc) goto fail;
	}
	if (p.generator && p.generator[0]) {
		uint16_t l = (uint16_t)strlen(p.generator);
		if (l > 255) l = 255;
		rc = dc_append_tlv(&tlv, &tlvLen, &tlvCap, DCHUNK_TLV_GENERATOR,
		                   p.generator, l);
		if (rc) goto fail;
	}
	{
		uint64_t now = (uint64_t)time(NULL);
		rc = dc_append_tlv(&tlv, &tlvLen, &tlvCap, DCHUNK_TLV_CREATED,
		                   &now, 8);
		if (rc) goto fail;
	}
	if (p.note && p.note[0]) {
		uint16_t l = (uint16_t)strlen(p.note);
		if (l > 255) l = 255;
		rc = dc_append_tlv(&tlv, &tlvLen, &tlvCap, DCHUNK_TLV_NOTE,
		                   p.note, l);
		if (rc) goto fail;
	}

	headerSize = DCHUNK_FILE_HEADER_FIXED_SIZE + tlvLen;
	if (headerSize > DCHUNK_MAX_HEADER_SIZE) {
		rc = DCHUNK_ERR_PARAM;
		goto fail;
	}

	memset(header, 0, sizeof(header));
	memcpy(header + 0, DCHUNK_FILE_MAGIC, 4);
	dc_put_u16(header + 4, DCHUNK_FORMAT_VERSION);
	dc_put_u16(header + 6, (uint16_t)headerSize);
	dc_put_u32(header + 8, 0); /* flags */
	dc_put_u32(header + 12, 0); /* headerCrc, filled below */
	dc_put_u32(header + 16, p.protocol);
	dc_put_u32(header + 20, p.targetChunkBytes);
	dc_put_u16(header + 24, p.compMethod);
	dc_put_u16(header + 26, p.compLevel);
	dc_put_u32(header + 28, tlvLen);

	/* CRC covers the whole header with the crc field zeroed. */
	fullHeader = (uint8_t *)malloc(headerSize);
	if (!fullHeader) {
		rc = DCHUNK_ERR_NOMEM;
		goto fail;
	}
	memcpy(fullHeader, header, sizeof(header));
	if (tlvLen)
		memcpy(fullHeader + sizeof(header), tlv, tlvLen);
	headerCrc = DChunk_Crc32(fullHeader, headerSize);
	dc_put_u32(header + 12, headerCrc);
	dc_put_u32(fullHeader + 12, headerCrc);

	rc = dc_io_write_all(&w->io, header, sizeof(header));
	if (rc != DCHUNK_OK)
		goto fail;
	if (tlvLen) {
		rc = dc_io_write_all(&w->io, tlv, tlvLen);
		if (rc != DCHUNK_OK)
			goto fail;
	}

	free(tlv);
	free(fullHeader);
	w->info.formatVersion = DCHUNK_FORMAT_VERSION;
	w->info.headerSize = (uint16_t)headerSize;
	w->info.protocol = p.protocol;
	w->info.targetChunkBytes = p.targetChunkBytes;
	w->info.compMethod = p.compMethod;
	w->info.compLevel = p.compLevel;
	w->info.tlvLength = tlvLen;
	return DCHUNK_OK;

fail:
	free(tlv);
	free(fullHeader);
	free(w->raw);
	free(w->comp);
	free(w->entries);
	memset(w, 0, sizeof(*w));
	return rc;
}

void DChunk_WriterFree(dchunk_writer_t *w)
{
	if (!w)
		return;
	free(w->raw);
	free(w->comp);
	free(w->entries);
	memset(w, 0, sizeof(*w));
}

static int dc_writer_append(dchunk_writer_t *w, const uint8_t *data,
                           uint32_t len)
{
	while (len > 0) {
		uint32_t room;
		uint32_t n;

		if (w->rawLen >= w->rawCap) {
			int rc = DChunk_FlushChunk(w);
			if (rc != DCHUNK_OK)
				return rc;
		}
		room = w->rawCap - w->rawLen;
		n = len < room ? len : room;
		memcpy(w->raw + w->rawLen, data, n);
		w->rawLen += n;
		data += n;
		len -= n;
		if (!w->haveStartFrame) {
			w->chunkStartFrame = w->recordFrame;
			w->haveStartFrame = 1;
		}
		if (w->rawLen >= w->params.targetChunkBytes) {
			int rc = DChunk_FlushChunk(w);
			if (rc != DCHUNK_OK)
				return rc;
		}
	}
	return DCHUNK_OK;
}

int DChunk_WriteRecord(dchunk_writer_t *w, uint32_t seq,
                       const void *payload, uint32_t len)
{
	uint8_t framing[8];
	int rc;

	if (!w || !payload)
		return DCHUNK_ERR_PARAM;
	if (len > DCHUNK_MAX_RECORD_BYTES)
		return dc_writer_set_error(w, DCHUNK_ERR_PARAM, "record too large");

	/* Keep a framed record inside one chunk whenever the chunk target
	   allows it (all engine configs do): boundary-flush first. */
	if (w->rawLen > 0 &&
	    (uint64_t)w->rawLen + 8u + len > w->params.targetChunkBytes) {
		rc = DChunk_FlushChunk(w);
		if (rc != DCHUNK_OK)
			return rc;
	}

	w->recordFrame = seq;
	dc_put_u32(framing + 0, seq);
	dc_put_u32(framing + 4, len);
	rc = dc_writer_append(w, framing, 8);
	if (rc != DCHUNK_OK)
		return rc;
	rc = dc_writer_append(w, (const uint8_t *)payload, len);
	if (rc != DCHUNK_OK)
		return rc;
	return DCHUNK_OK;
}

int DChunk_WriteRaw(dchunk_writer_t *w, const void *data, uint32_t len)
{
	if (!w || !data)
		return DCHUNK_ERR_PARAM;
	w->recordFrame = 0;
	return dc_writer_append(w, (const uint8_t *)data, len);
}

int DChunk_Finish(dchunk_writer_t *w)
{
	uint8_t indexHeader[DCHUNK_INDEX_HEADER_SIZE];
	uint8_t trailer[DCHUNK_TRAILER_SIZE];
	uint8_t *blob = NULL;
	uint32_t entrySize = DCHUNK_INDEX_ENTRY_SIZE_V1;
	uint32_t blobLen;
	uint32_t indexCrc;
	long indexOffset;
	uint32_t i;
	int rc;

	if (!w)
		return DCHUNK_ERR_PARAM;
	if (w->finalized)
		return DCHUNK_OK;

	rc = DChunk_FlushChunk(w);
	if (rc != DCHUNK_OK)
		return rc;

	blobLen = w->entryCount * entrySize;
	if (blobLen) {
		blob = (uint8_t *)calloc(1, blobLen);
		if (!blob)
			return dc_writer_set_error(w, DCHUNK_ERR_NOMEM, NULL);
		for (i = 0; i < w->entryCount; i++) {
			uint8_t *e = blob + (size_t)i * entrySize;
			const dchunk_index_entry_t *src = &w->entries[i];
			dc_put_u64(e + 0, src->offset);
			dc_put_u32(e + 8, src->chunkId);
			dc_put_u32(e + 12, src->startFrame);
			dc_put_u32(e + 16, src->uncompressedSize);
			dc_put_u32(e + 20, src->compressedSize);
			dc_put_u16(e + 24, src->compMethod);
			dc_put_u16(e + 26, src->compLevel);
			dc_put_u32(e + 28, src->crc32);
			dc_put_u32(e + 32, src->flags);
			/* e[36..47] reserved zero (future fields) */
		}
	}
	indexCrc = DChunk_Crc32(blob ? blob : (const uint8_t *)"", blobLen);

	memset(indexHeader, 0, sizeof(indexHeader));
	memcpy(indexHeader + 0, DCHUNK_INDEX_MAGIC, 4);
	dc_put_u16(indexHeader + 4, DCHUNK_INDEX_VERSION);
	dc_put_u16(indexHeader + 6, entrySize);
	dc_put_u32(indexHeader + 8, w->entryCount);
	dc_put_u32(indexHeader + 12, indexCrc);
	dc_put_u64(indexHeader + 16, 0);

	indexOffset = w->io.tell(w->io.ctx);
	if (indexOffset < 0) {
		free(blob);
		return dc_writer_set_error(w, DCHUNK_ERR_IO, "tell failed");
	}

	rc = dc_io_write_all(&w->io, indexHeader, sizeof(indexHeader));
	if (rc == DCHUNK_OK && blobLen)
		rc = dc_io_write_all(&w->io, blob, blobLen);
	free(blob);
	if (rc != DCHUNK_OK)
		return dc_writer_set_error(w, rc, "write index failed");

	memset(trailer, 0, sizeof(trailer));
	memcpy(trailer + 0, DCHUNK_TRAILER_MAGIC, 4);
	dc_put_u16(trailer + 4, DCHUNK_TRAILER_VERSION);
	dc_put_u16(trailer + 6, 0); /* flags */
	dc_put_u64(trailer + 8, (uint64_t)indexOffset);
	dc_put_u32(trailer + 16, DCHUNK_INDEX_HEADER_SIZE + blobLen);
	dc_put_u32(trailer + 20,
	           DChunk_Crc32(trailer, DCHUNK_TRAILER_SIZE - 4));
	rc = dc_io_write_all(&w->io, trailer, sizeof(trailer));
	if (rc != DCHUNK_OK)
		return dc_writer_set_error(w, rc, "write trailer failed");

	w->finalized = 1;
	return DCHUNK_OK;
}

/* -------------------------------------------------------------------------
** reader
** ------------------------------------------------------------------------- */

static int dc_reader_set_error(dchunk_reader_t *r, int code, const char *detail)
{
	r->lastError = code;
	dc_set_error(r->errMsg, sizeof(r->errMsg), code, detail);
	return code;
}

static int dc_entry_compare(const void *a, const void *b)
{
	const dchunk_index_entry_t *ea = (const dchunk_index_entry_t *)a;
	const dchunk_index_entry_t *eb = (const dchunk_index_entry_t *)b;

	if (ea->startFrame < eb->startFrame) return -1;
	if (ea->startFrame > eb->startFrame) return 1;
	if (ea->chunkId < eb->chunkId) return -1;
	if (ea->chunkId > eb->chunkId) return 1;
	return 0;
}

static void dc_index_sort(dchunk_index_t *idx)
{
	if (idx->count > 1 && idx->entries)
		qsort(idx->entries, idx->count, sizeof(*idx->entries),
		      dc_entry_compare);
}

static int dc_parse_header(dchunk_reader_t *r)
{
	uint8_t fixed[DCHUNK_FILE_HEADER_FIXED_SIZE];
	uint8_t *hb;
	uint32_t headerSize, tlvLen, storedCrc, calcCrc;
	uint32_t p;
	int n;

	if (r->io.seek(r->io.ctx, 0, DC_SEEK_SET) < 0)
		return dc_reader_set_error(r, DCHUNK_ERR_IO, "seek header");
	n = dc_io_read(&r->io, fixed, sizeof(fixed));
	if (n < 4)
		return dc_reader_set_error(r, DCHUNK_ERR_TRUNCATED,
		                           "short file header");
	if (!DChunk_IsMagic(fixed))
		return DCHUNK_ERR_MAGIC;
	if (n < (int)sizeof(fixed))
		return dc_reader_set_error(r, DCHUNK_ERR_TRUNCATED,
		                           "short file header");

	r->info.formatVersion = dc_get_u16(fixed + 4);
	headerSize = dc_get_u16(fixed + 6);
	r->info.headerSize = (uint16_t)headerSize;
	r->info.flags = dc_get_u32(fixed + 8);
	r->info.protocol = dc_get_u32(fixed + 16);
	r->info.targetChunkBytes = dc_get_u32(fixed + 20);
	r->info.compMethod = dc_get_u16(fixed + 24);
	r->info.compLevel = dc_get_u16(fixed + 26);
	tlvLen = dc_get_u32(fixed + 28);
	r->info.tlvLength = tlvLen;

	if (headerSize < DCHUNK_FILE_HEADER_FIXED_SIZE ||
	    headerSize > DCHUNK_MAX_HEADER_SIZE)
		return dc_reader_set_error(r, DCHUNK_ERR_FORMAT,
		                           "headerSize out of range");
	if ((uint64_t)DCHUNK_FILE_HEADER_FIXED_SIZE + tlvLen > headerSize)
		return dc_reader_set_error(r, DCHUNK_ERR_FORMAT,
		                           "tlvLength exceeds headerSize");
	if (r->info.formatVersion > DCHUNK_FORMAT_VERSION)
		r->index.flags |= DCHUNK_READER_FUTURE_VERSION;

	hb = (uint8_t *)malloc(headerSize);
	if (!hb)
		return dc_reader_set_error(r, DCHUNK_ERR_NOMEM, NULL);
	if (r->io.seek(r->io.ctx, 0, DC_SEEK_SET) < 0) {
		free(hb);
		return dc_reader_set_error(r, DCHUNK_ERR_IO, "seek header");
	}
	n = dc_io_read(&r->io, hb, headerSize);
	if (n != (int)headerSize) {
		free(hb);
		return dc_reader_set_error(r, DCHUNK_ERR_TRUNCATED,
		                           "header truncated");
	}

	storedCrc = dc_get_u32(hb + 12);
	dc_put_u32(hb + 12, 0);
	calcCrc = DChunk_Crc32(hb, headerSize);
	if (calcCrc != storedCrc) {
		free(hb);
		return dc_reader_set_error(r, DCHUNK_ERR_CORRUPT,
		                           "file header checksum mismatch");
	}

	/* Parse the extensible TLV area. Unknown tags are skipped, which is
	   what makes added/removed header fields cross-version tolerant. */
	p = DCHUNK_FILE_HEADER_FIXED_SIZE;
	while (p + 4 <= headerSize) {
		uint16_t tag = dc_get_u16(hb + p);
		uint16_t len = dc_get_u16(hb + p + 2);
		uint32_t valueStart = p + 4;

		if ((uint64_t)valueStart + len > headerSize)
			break;
		switch (tag) {
		case DCHUNK_TLV_GAME:
			if (len > 0) {
				uint32_t copy = len < sizeof(r->info.game) - 1
				              ? len : sizeof(r->info.game) - 1;
				memcpy(r->info.game, hb + valueStart, copy);
				r->info.game[copy] = '\0';
			}
			break;
		case DCHUNK_TLV_GENERATOR:
			if (len > 0) {
				uint32_t copy = len < sizeof(r->info.generator) - 1
				              ? len : sizeof(r->info.generator) - 1;
				memcpy(r->info.generator, hb + valueStart, copy);
				r->info.generator[copy] = '\0';
			}
			break;
		case DCHUNK_TLV_CREATED:
			if (len >= 8)
				r->info.created = dc_get_u64(hb + valueStart);
			break;
		default:
			/* forward/backward compatibility: ignore unknown fields */
			break;
		}
		p = valueStart + len;
	}

	free(hb);
	return DCHUNK_OK;
}

static int dc_read_index_block(dchunk_reader_t *r, uint64_t indexOffset,
                               uint32_t indexSize)
{
	uint8_t ih[DCHUNK_INDEX_HEADER_SIZE];
	uint8_t *blob = NULL;
	uint32_t version, entrySize, count, crcStored, crcCalc;
	uint64_t blobBytes;
	uint32_t i;
	int n;

	if (indexSize < DCHUNK_INDEX_HEADER_SIZE)
		return DCHUNK_ERR_FORMAT;
	if (r->io.seek(r->io.ctx, (long)indexOffset, DC_SEEK_SET) < 0)
		return DCHUNK_ERR_IO;
	n = dc_io_read(&r->io, ih, sizeof(ih));
	if (n != (int)sizeof(ih))
		return DCHUNK_ERR_TRUNCATED;
	if (memcmp(ih + 0, DCHUNK_INDEX_MAGIC, 4) != 0)
		return DCHUNK_ERR_FORMAT;

	version = dc_get_u16(ih + 4);
	entrySize = dc_get_u16(ih + 6);
	count = dc_get_u32(ih + 8);
	crcStored = dc_get_u32(ih + 12);

	if (version != DCHUNK_INDEX_VERSION) {
		if (version < DCHUNK_INDEX_VERSION ||
		    version > 0xffffu)
			return DCHUNK_ERR_VERSION;
		r->index.flags |= DCHUNK_READER_FUTURE_VERSION;
	}
	if (entrySize < DCHUNK_INDEX_ENTRY_BASE_SIZE ||
	    entrySize > DCHUNK_INDEX_ENTRY_MAX_SIZE)
		return DCHUNK_ERR_FORMAT;
	if (count > DCHUNK_MAX_ENTRIES)
		return DCHUNK_ERR_FORMAT;
	blobBytes = (uint64_t)count * entrySize;
	if ((uint64_t)DCHUNK_INDEX_HEADER_SIZE + blobBytes != indexSize)
		return DCHUNK_ERR_FORMAT;

	if (blobBytes) {
		blob = (uint8_t *)malloc((size_t)blobBytes);
		if (!blob)
			return DCHUNK_ERR_NOMEM;
		n = dc_io_read(&r->io, blob, (size_t)blobBytes);
		if ((uint64_t)n != blobBytes) {
			free(blob);
			return DCHUNK_ERR_TRUNCATED;
		}
		crcCalc = DChunk_Crc32(blob, (uint32_t)blobBytes);
		if (crcCalc != crcStored) {
			free(blob);
			return DCHUNK_ERR_CORRUPT;
		}
	}

	r->index.entries = (dchunk_index_entry_t *)calloc(
		count ? count : 1, sizeof(*r->index.entries));
	if (!r->index.entries) {
		free(blob);
		return DCHUNK_ERR_NOMEM;
	}
	r->index.version = version;
	r->index.entrySize = entrySize;
	r->index.count = count;
	r->index.indexOffset = indexOffset;
	r->index.indexSize = indexSize;

	for (i = 0; i < count; i++) {
		const uint8_t *e = blob + (size_t)i * entrySize;
		dchunk_index_entry_t *out = &r->index.entries[i];

		out->offset = dc_get_u64(e + 0);
		out->chunkId = dc_get_u32(e + 8);
		out->startFrame = dc_get_u32(e + 12);
		out->uncompressedSize = dc_get_u32(e + 16);
		out->compressedSize = dc_get_u32(e + 20);
		out->compMethod = dc_get_u16(e + 24);
		out->compLevel = dc_get_u16(e + 26);
		out->crc32 = dc_get_u32(e + 28);
		out->flags = dc_get_u32(e + 32);

		if (out->uncompressedSize > DCHUNK_MAX_CHUNK_BYTES ||
		    out->compressedSize > DCHUNK_MAX_CHUNK_BYTES +
		        (DCHUNK_MAX_CHUNK_BYTES >> 3) + 64) {
			free(blob);
			free(r->index.entries);
			r->index.entries = NULL;
			return DCHUNK_ERR_FORMAT;
		}
	}
	free(blob);
	dc_index_sort(&r->index);
	return DCHUNK_OK;
}

/* Recovery path for files without a usable trailer/index (interrupted
   recording, truncated last chunk, lost index): walk the chunk chain
   from the header end and index every complete chunk. */
static int dc_scan_index(dchunk_reader_t *r)
{
	uint64_t pos = r->info.headerSize;
	uint32_t cap = 0;
	dchunk_index_entry_t *entries = NULL;
	uint32_t count = 0;
	uint8_t ch[DCHUNK_CHUNK_HEADER_SIZE];

	for (;;) {
		int n;
		uint32_t uncomp, comp, method, level, crc, startFrame, chunkId;
		dchunk_index_entry_t *ne;

		if (pos + DCHUNK_CHUNK_HEADER_SIZE > r->fileSize) {
			if (pos < r->fileSize)
				r->index.flags |= DCHUNK_READER_LAST_INCOMPLETE;
			break;
		}
		if (r->io.seek(r->io.ctx, (long)pos, DC_SEEK_SET) < 0)
			break;
		n = dc_io_read(&r->io, ch, sizeof(ch));
		if (n != (int)sizeof(ch)) {
			r->index.flags |= DCHUNK_READER_LAST_INCOMPLETE;
			break;
		}
		if (memcmp(ch, DCHUNK_CHUNK_MAGIC, 4) != 0) {
			r->index.flags |= DCHUNK_READER_LAST_INCOMPLETE;
			break;
		}
		chunkId = dc_get_u32(ch + 4);
		startFrame = dc_get_u32(ch + 12);
		uncomp = dc_get_u32(ch + 16);
		comp = dc_get_u32(ch + 20);
		method = dc_get_u16(ch + 24);
		level = dc_get_u16(ch + 26);
		crc = dc_get_u32(ch + 28);

		if (uncomp > DCHUNK_MAX_CHUNK_BYTES ||
		    comp > DCHUNK_MAX_CHUNK_BYTES +
		        (DCHUNK_MAX_CHUNK_BYTES >> 3) + 64 ||
		    (method != DCHUNK_COMP_NONE &&
		     method != DCHUNK_COMP_ZLIB)) {
			r->index.flags |= DCHUNK_READER_LAST_INCOMPLETE;
			break;
		}
		/* Header present but payload does not fit: incomplete last
		   chunk (or a missing block). */
		if (pos + DCHUNK_CHUNK_HEADER_SIZE + comp > r->fileSize) {
			r->index.flags |= DCHUNK_READER_LAST_INCOMPLETE;
			break;
		}

		if (count >= cap) {
			uint32_t newCap = cap ? cap * 2 : 256;
			dchunk_index_entry_t *tmp = (dchunk_index_entry_t *)realloc(
				entries, newCap * sizeof(*entries));
			if (!tmp) {
				free(entries);
				return DCHUNK_ERR_NOMEM;
			}
			entries = tmp;
			cap = newCap;
		}
		ne = &entries[count++];
		memset(ne, 0, sizeof(*ne));
		ne->offset = pos;
		ne->chunkId = chunkId;
		ne->startFrame = startFrame;
		ne->uncompressedSize = uncomp;
		ne->compressedSize = comp;
		ne->compMethod = (uint16_t)method;
		ne->compLevel = (uint16_t)level;
		ne->crc32 = crc;

		pos += DCHUNK_CHUNK_HEADER_SIZE + comp;
		if (count > DCHUNK_MAX_ENTRIES)
			break;
	}

	if (count == 0) {
		free(entries);
		return dc_reader_set_error(r, DCHUNK_ERR_TRUNCATED,
		                           "no complete chunks found");
	}

	r->index.entries = entries;
	r->index.count = count;
	r->index.entrySize = DCHUNK_INDEX_ENTRY_SIZE_V1;
	r->index.version = DCHUNK_INDEX_VERSION;
	r->index.flags |= DCHUNK_READER_RECOVERED;
	dc_index_sort(&r->index);
	return DCHUNK_OK;
}

int DChunk_ReaderOpen(dchunk_reader_t *r, const dchunk_io_t *io)
{
	uint8_t trailer[DCHUNK_TRAILER_SIZE];
	uint64_t indexOffset;
	uint32_t indexSize, trailerCrc;
	int n, rc;

	if (!r || !io || !io->read || !io->seek || !io->tell)
		return DCHUNK_ERR_PARAM;

	memset(r, 0, sizeof(*r));
	r->io = *io;
	r->loadedIndex = -1;
	r->lastError = DCHUNK_OK;

	r->fileSize = (uint64_t)dc_io_size(&r->io);
	if ((long)r->fileSize < 0)
		return dc_reader_set_error(r, DCHUNK_ERR_IO, "cannot determine size");

	rc = dc_parse_header(r);
	if (rc != DCHUNK_OK)
		return rc; /* DCHUNK_ERR_MAGIC lets the caller use legacy path */

	/* Preferred path: trailing trailer -> index. */
	if (r->fileSize >= DCHUNK_TRAILER_SIZE) {
		if (r->io.seek(r->io.ctx,
		               (long)(r->fileSize - DCHUNK_TRAILER_SIZE),
		               DC_SEEK_SET) >= 0) {
			n = dc_io_read(&r->io, trailer, sizeof(trailer));
			if (n == (int)sizeof(trailer) &&
			    memcmp(trailer + 0, DCHUNK_TRAILER_MAGIC, 4) == 0 &&
			    dc_get_u16(trailer + 4) == DCHUNK_TRAILER_VERSION) {
				trailerCrc = dc_get_u32(trailer + 20);
				if (DChunk_Crc32(trailer, DCHUNK_TRAILER_SIZE - 4) ==
				    trailerCrc) {
					indexOffset = dc_get_u64(trailer + 8);
					indexSize = dc_get_u32(trailer + 16);
					if (indexOffset + indexSize <= r->fileSize) {
						rc = dc_read_index_block(r, indexOffset, indexSize);
						if (rc == DCHUNK_OK)
							return DCHUNK_OK;
						/* damaged/inconsistent index: drop only the index
						   and recover by scanning; keep parsed header. */
						free(r->index.entries);
						memset(&r->index, 0, sizeof(r->index));
						r->loadedIndex = -1;
					}
				}
			}
		}
	}

	/* Recovery: scan the chunk chain. */
	rc = dc_scan_index(r);
	if (rc == DCHUNK_OK)
		dc_reader_set_error(r, DCHUNK_OK, NULL);
	return rc;
}

static int dc_load_index(dchunk_reader_t *r, uint32_t idx)
{
	const dchunk_index_entry_t *e;
	uint8_t ch[DCHUNK_CHUNK_HEADER_SIZE];
	uint32_t chunkId, startFrame, uncomp, comp, method, level, crc;
	int readN;
	int zr;
	z_stream zs;

	if (idx >= r->index.count)
		return dc_reader_set_error(r, DCHUNK_ERR_PARAM,
		                           "chunk index out of range");
	e = &r->index.entries[idx];

	if (r->loadedIndex == (int)idx && r->chunkBuf)
		return DCHUNK_OK;

	if (r->io.seek(r->io.ctx, (long)e->offset, DC_SEEK_SET) < 0)
		return dc_reader_set_error(r, DCHUNK_ERR_IO, "seek to chunk");
	readN = dc_io_read(&r->io, ch, sizeof(ch));
	if (readN != (int)sizeof(ch))
		return dc_reader_set_error(r, DCHUNK_ERR_MISSING,
		                           "chunk header absent");
	if (memcmp(ch, DCHUNK_CHUNK_MAGIC, 4) != 0)
		return dc_reader_set_error(r, DCHUNK_ERR_MISSING,
		                           "chunk magic not found at index offset");

	chunkId = dc_get_u32(ch + 4);
	startFrame = dc_get_u32(ch + 12);
	uncomp = dc_get_u32(ch + 16);
	comp = dc_get_u32(ch + 20);
	method = dc_get_u16(ch + 24);
	level = dc_get_u16(ch + 26);
	crc = dc_get_u32(ch + 28);
	(void)startFrame;
	(void)level;

	if (chunkId != e->chunkId)
		return dc_reader_set_error(r, DCHUNK_ERR_CORRUPT,
		                           "chunk id disagrees with index");
	if (uncomp != e->uncompressedSize || comp != e->compressedSize ||
	    method != e->compMethod)
		return dc_reader_set_error(r, DCHUNK_ERR_CORRUPT,
		                           "chunk header disagrees with index");
	if ((uint64_t)e->offset + DCHUNK_CHUNK_HEADER_SIZE + comp >
	    r->fileSize)
		return dc_reader_set_error(r, DCHUNK_ERR_MISSING,
		                           "chunk payload beyond end of file");

	r->compBuf = dc_realloc(r->compBuf, &r->compCap, comp ? comp : 1);
	if (!r->compBuf)
		return dc_reader_set_error(r, DCHUNK_ERR_NOMEM, NULL);
	if (comp) {
		readN = dc_io_read(&r->io, r->compBuf, comp);
		if ((uint32_t)readN != comp)
			return dc_reader_set_error(r, DCHUNK_ERR_MISSING,
			                           "chunk payload short read");
	}

	r->chunkBuf = dc_realloc(r->chunkBuf, &r->chunkBufCap,
	                          uncomp ? uncomp : 1);
	if (!r->chunkBuf)
		return dc_reader_set_error(r, DCHUNK_ERR_NOMEM, NULL);

	if (method == DCHUNK_COMP_NONE) {
		if (comp != uncomp)
			return dc_reader_set_error(r, DCHUNK_ERR_FORMAT,
			                           "stored chunk size mismatch");
		if (comp)
			memcpy(r->chunkBuf, r->compBuf, comp);
		r->chunkLen = uncomp;
	} else if (method == DCHUNK_COMP_ZLIB) {
		memset(&zs, 0, sizeof(zs));
		zr = inflateInit(&zs);
		if (zr != Z_OK)
			return dc_reader_set_error(r, DCHUNK_ERR_IO,
			                           zError(zr));
		zs.next_in = r->compBuf;
		zs.avail_in = comp;
		zs.next_out = r->chunkBuf;
		zs.avail_out = uncomp;
		zr = inflate(&zs, Z_FINISH);
		if (zr != Z_STREAM_END || zs.total_out != uncomp) {
			inflateEnd(&zs);
			return dc_reader_set_error(r, DCHUNK_ERR_CORRUPT,
			                           zs.msg ? zs.msg : "inflate failed");
		}
		inflateEnd(&zs);
		r->chunkLen = uncomp;
	} else {
		return dc_reader_set_error(r, DCHUNK_ERR_UNSUPPORTED,
		                           "unknown chunk compression");
	}

	if (DChunk_Crc32(r->chunkBuf, r->chunkLen) != crc)
		return dc_reader_set_error(r, DCHUNK_ERR_CORRUPT,
		                           "chunk checksum mismatch");

	r->loadedIndex = (int)idx;
	r->chunkPos = 0;
	r->currentFrame = e->startFrame;
	r->statChunksLoaded++;
	r->lastError = DCHUNK_OK;
	r->errMsg[0] = '\0';
	return DCHUNK_OK;
}

int DChunk_LoadIndex(dchunk_reader_t *r, uint32_t indexPosition)
{
	if (!r)
		return DCHUNK_ERR_PARAM;
	return dc_load_index(r, indexPosition);
}

int DChunk_SeekIndex(dchunk_reader_t *r, uint32_t indexPosition)
{
	int rc;

	if (!r)
		return DCHUNK_ERR_PARAM;
	rc = dc_load_index(r, indexPosition);
	if (rc != DCHUNK_OK)
		return rc;
	r->chunkPos = 0;
	return DCHUNK_OK;
}

int DChunk_SeekFrame(dchunk_reader_t *r, uint32_t frame)
{
	uint32_t lo, hi, idx;
	uint32_t pos = 0;
	uint32_t targetPos = 0;
	uint32_t foundFrame;
	int rc;

	if (!r)
		return DCHUNK_ERR_PARAM;
	if (r->index.count == 0)
		return dc_reader_set_error(r, DCHUNK_ERR_TRUNCATED,
		                           "index is empty");

	/* binary search: last entry whose startFrame <= frame */
	lo = 0;
	hi = r->index.count;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (r->index.entries[mid].startFrame <= frame)
			lo = mid + 1;
		else
			hi = mid;
	}
	idx = lo ? lo - 1 : 0;

	rc = dc_load_index(r, idx);
	if (rc != DCHUNK_OK)
		return rc;

	foundFrame = r->index.entries[idx].startFrame;

	/* Walk the framed records inside the chunk to the exact frame. */
	while (pos + 8 <= r->chunkLen) {
		uint32_t seq = dc_get_u32(r->chunkBuf + pos);
		uint32_t recLen = dc_get_u32(r->chunkBuf + pos + 4);

		if (seq == 0xffffffffu && recLen == 0xffffffffu) {
			targetPos = pos; /* end-of-demo terminator */
			foundFrame = seq;
			break;
		}
		if (recLen > r->chunkLen - pos - 8)
			return dc_reader_set_error(r, DCHUNK_ERR_CORRUPT,
			                           "record framing exceeds chunk");
		if (seq >= frame) {
			targetPos = pos;
			foundFrame = seq;
			break;
		}
		pos += 8 + recLen;
	}

	r->chunkPos = targetPos;
	r->currentFrame = foundFrame;
	r->statSeeks++;
	r->lastError = DCHUNK_OK;
	r->errMsg[0] = '\0';
	return DCHUNK_OK;
}

int DChunk_Read(dchunk_reader_t *r, void *buf, size_t len)
{
	uint8_t *out = (uint8_t *)buf;
	size_t total = 0;

	if (!r || !buf)
		return -1;

	while (len > 0) {
		if (r->chunkPos >= r->chunkLen) {
			uint32_t next = (r->loadedIndex < 0)
			              ? 0u : (uint32_t)(r->loadedIndex + 1);
			if (next >= r->index.count)
				break; /* clean end of stream */
			if (dc_load_index(r, next) != DCHUNK_OK)
				break; /* lastError/errMsg already set */
		}
		{
			uint32_t avail = r->chunkLen - r->chunkPos;
			uint32_t n = (uint32_t)(len < avail ? len : avail);
			memcpy(out, r->chunkBuf + r->chunkPos, n);
			r->chunkPos += n;
			out += n;
			len -= n;
			total += n;
		}
	}
	return (int)total;
}

void DChunk_ReaderClose(dchunk_reader_t *r)
{
	if (!r)
		return;
	free(r->chunkBuf);
	free(r->compBuf);
	free(r->index.entries);
	memset(r, 0, sizeof(*r));
}
