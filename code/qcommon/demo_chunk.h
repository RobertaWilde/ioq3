/*
===========================================================================

DCHUNK - chunked, compressed, versioned demo container for ioq3

The legacy demo file is a flat stream of framed server messages:

    int32_t sequence; int32_t length; byte data[length]; ...
    int32_t -1; int32_t -1;            (end of demo)

DCHUNK wraps that exact byte stream in independently compressed chunks.
Every chunk can be decompressed on its own, so playback/seek never has to
decode the whole recording.  A trailing index maps every chunk to its
starting frame, compression parameters and a checksum, enabling binary
search + random access by chunk.

The container is versioned and extensible:
  - the file header carries formatVersion/headerSize and a TLV area, so
    new header fields can be added (and old fields removed) without
    breaking readers that skip unknown TLV tags;
  - index entries use a prefix-stable on-disk stride (entrySize) and the
    decoded in-memory entry always exposes the base fields;
  - the inner demo stream is byte-identical to a legacy .dm_<protocol>
    recording, so the game protocol marker stored in the header is the
    only version coupling at the game level.

This module has no engine dependencies: IO goes through dchunk_io_t and
compression is zlib.  The engine provides an FS_* adapter; the standalone
tool/tests provide a stdio adapter.

===========================================================================
*/

#ifndef DCHUNK_H
#define DCHUNK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- on-disk identifiers (all multi-byte integers are little-endian) ---- */

#define DCHUNK_FILE_MAGIC     "Q3DC"   /* file header magic, 4 bytes */
#define DCHUNK_CHUNK_MAGIC    "DCHK"   /* per-chunk header magic, 4 bytes */
#define DCHUNK_INDEX_MAGIC    "Q3IX"   /* index block magic, 4 bytes */
#define DCHUNK_TRAILER_MAGIC  "Q3EN"   /* end-of-file trailer magic, 4 bytes */

#define DCHUNK_FORMAT_VERSION   1u
#define DCHUNK_INDEX_VERSION    1u
#define DCHUNK_TRAILER_VERSION  1u

/* Fixed sizes of the on-disk structures. */
#define DCHUNK_FILE_HEADER_FIXED_SIZE   32u
#define DCHUNK_CHUNK_HEADER_SIZE        32u
#define DCHUNK_INDEX_HEADER_SIZE        24u
#define DCHUNK_TRAILER_SIZE             24u

/* Index entry v1 uses 48 bytes on disk; the base fields occupy the first
   44 bytes.  Larger strides (future fields) and the smaller 44-byte
   base-only stride (fields removed) are both accepted when reading. */
#define DCHUNK_INDEX_ENTRY_BASE_SIZE    44u
#define DCHUNK_INDEX_ENTRY_SIZE_V1      48u
#define DCHUNK_INDEX_ENTRY_MAX_SIZE     1024u

#define DCHUNK_DEFAULT_CHUNK_BYTES      (1u << 20)  /* 1 MiB raw per chunk */
#define DCHUNK_MIN_CHUNK_BYTES          256u
#define DCHUNK_MAX_CHUNK_BYTES          (256u << 20) /* 256 MiB */

#define DCHUNK_MAX_HEADER_SIZE          (1u << 20)
#define DCHUNK_MAX_ENTRIES              10000000u
#define DCHUNK_MAX_RECORD_BYTES         (1u << 20) /* frame-walk guard */

/* Header TLV tags.  Readers must skip tags they do not know. */
enum {
    DCHUNK_TLV_GAME     = 1,  /* UTF-8 game/mod name, e.g. "baseq3" */
    DCHUNK_TLV_CREATED  = 2,  /* uint64 unix creation time */
    DCHUNK_TLV_GENERATOR= 3,  /* UTF-8 generator string */
    DCHUNK_TLV_NOTE     = 4   /* UTF-8 free-form note */
};

enum {
    DCHUNK_COMP_NONE = 0,  /* payload stored uncompressed */
    DCHUNK_COMP_ZLIB = 1   /* zlib (deflate) stream, per chunk */
};

/* Reader/writer status codes. */
typedef enum {
    DCHUNK_OK = 0,
    DCHUNK_ERR_IO = -1,          /* underlying IO failure / short read */
    DCHUNK_ERR_MAGIC = -2,       /* not a DCHUNK file */
    DCHUNK_ERR_VERSION = -3,     /* unsupported/impossible version */
    DCHUNK_ERR_CORRUPT = -4,     /* checksum or decompression failure */
    DCHUNK_ERR_MISSING = -5,     /* indexed chunk/header/payload absent */
    DCHUNK_ERR_TRUNCATED = -6,   /* file ends inside a structure */
    DCHUNK_ERR_FORMAT = -7,      /* inconsistent/illegal layout */
    DCHUNK_ERR_PARAM = -8,       /* bad API parameter */
    DCHUNK_ERR_NOMEM = -9,
    DCHUNK_ERR_UNSUPPORTED = -10/* unknown compression method etc. */
} dchunk_status_t;

/* Bit flags reported by the reader. */
#define DCHUNK_READER_RECOVERED      0x1u /* index/trailer missing; scanned */
#define DCHUNK_READER_LAST_INCOMPLETE 0x2u /* scan hit a truncated last chunk */
#define DCHUNK_READER_FUTURE_VERSION 0x4u /* format/index version newer */

/* ---- IO abstraction (engine maps this to FS_*; tests use stdio) ---- */

/* Origin values passed to dchunk_io_t.seek (stdio order). */
enum {
    DCHUNK_SEEK_SET = 0,
    DCHUNK_SEEK_CUR = 1,
    DCHUNK_SEEK_END = 2
};

typedef struct dchunk_io_s {
    void *ctx;
    /* read up to len bytes; returns number of bytes read (0 at EOF),
       or a negative value on error. */
    int  (*read)(void *ctx, void *buf, size_t len);
    /* write all bytes; returns number of bytes written or negative. */
    int  (*write)(void *ctx, const void *buf, size_t len);
    /* seek to offset from SEEK_SET/SEEK_CUR/SEEK_END; returns the new
       absolute position or -1 on error. */
    long (*seek)(void *ctx, long offset, int origin);
    /* current absolute position or -1. */
    long (*tell)(void *ctx);
} dchunk_io_t;

/* Attach a stdio FILE* (fopen mode "rb" for reading, "wb" for writing). */
int DChunk_IoInitStdio(dchunk_io_t *io, void *file);

/* ---- Index entry: the required "chunk / start frame / compression
   parameters / checksum" tuple, decoded from the on-disk index. ---- */

typedef struct dchunk_index_entry_s {
    uint64_t offset;             /* file offset of the chunk header */
    uint32_t chunkId;            /* contiguous 0-based chunk ordinal */
    uint32_t startFrame;        /* sequence of the first record in chunk */
    uint32_t uncompressedSize;  /* raw legacy-stream bytes in chunk */
    uint32_t compressedSize;     /* on-disk payload bytes */
    uint16_t compMethod;        /* DCHUNK_COMP_* */
    uint16_t compLevel;          /* compression level (0..9) */
    uint32_t crc32;              /* CRC-32 of uncompressed payload */
    uint32_t flags;
} dchunk_index_entry_t;

typedef struct dchunk_index_s {
    uint32_t version;            /* on-disk index version */
    uint32_t entrySize;          /* on-disk stride */
    uint32_t count;
    dchunk_index_entry_t *entries; /* sorted by startFrame after open */
    uint64_t indexOffset;
    uint32_t indexSize;
    uint32_t flags;              /* DCHUNK_READER_* */
} dchunk_index_t;

typedef struct dchunk_file_info_s {
    uint16_t formatVersion;
    uint16_t headerSize;
    uint32_t flags;
    uint32_t protocol;           /* game protocol marker (TLV/fixed) */
    uint32_t targetChunkBytes;
    uint16_t compMethod;
    uint16_t compLevel;
    uint32_t tlvLength;
    char     game[64];           /* DCHUNK_TLV_GAME, empty if absent */
    char     generator[64];
    uint64_t created;
} dchunk_file_info_t;

/* ---- Writer ---- */

typedef struct dchunk_writer_params_s {
    uint32_t targetChunkBytes;   /* 0 => DCHUNK_DEFAULT_CHUNK_BYTES */
    uint16_t compMethod;         /* 0 => DCHUNK_COMP_ZLIB */
    uint16_t compLevel;          /* 0..9, default 6 */
    uint32_t protocol;           /* game protocol marker, e.g. 71 */
    const char *game;            /* optional TLV strings (NULL allowed) */
    const char *generator;
    const char *note;
} dchunk_writer_params_t;

typedef struct dchunk_writer_s {
    dchunk_io_t io;
    dchunk_writer_params_t params;
    dchunk_file_info_t info;

    uint8_t  *raw;               /* accumulation buffer for current chunk */
    uint32_t  rawCap;
    uint32_t  rawLen;

    uint8_t  *comp;              /* compression scratch buffer */
    uint32_t  compCap;
    uint32_t  compUsed;          /* valid compressed payload length */

    dchunk_index_entry_t *entries;
    uint32_t  entryCount;
    uint32_t  entryCap;

    uint32_t  chunkId;
    uint32_t  chunkStartFrame;
    int       haveStartFrame;
    uint32_t  recordFrame;       /* frame of the record being appended */

    int       finalized;
    int       lastError;
    char      errMsg[192];
} dchunk_writer_t;

/* Initializes a writer and writes the file header.  The IO must be opened
   for writing and positioned at 0. */
int DChunk_WriterInit(dchunk_writer_t *w, const dchunk_io_t *io,
                      const dchunk_writer_params_t *params);

/* Appends one legacy framed record: [seq:u32LE][len:u32LE][payload].
   seq is the demo message sequence used as the chunk start-frame tag. */
int DChunk_WriteRecord(dchunk_writer_t *w, uint32_t seq,
                       const void *payload, uint32_t len);

/* Appends raw legacy-stream bytes (used for the [-1][-1] terminator). */
int DChunk_WriteRaw(dchunk_writer_t *w, const void *data, uint32_t len);

/* Flushes the current chunk if it contains data. */
int DChunk_FlushChunk(dchunk_writer_t *w);

/* Writes the trailing index + trailer.  After this the file is complete
   and readable by DChunk_ReaderOpen.  Idempotent. */
int DChunk_Finish(dchunk_writer_t *w);

/* Releases all heap memory held by the writer (does not close the IO). */
void DChunk_WriterFree(dchunk_writer_t *w);

/* ---- Reader ---- */

typedef struct dchunk_reader_s {
    dchunk_io_t io;
    dchunk_file_info_t info;
    dchunk_index_t index;

    uint8_t  *chunkBuf;          /* decompressed current chunk */
    uint32_t  chunkBufCap;
    uint32_t  chunkLen;
    uint32_t  chunkPos;
    int       loadedIndex;       /* index array position currently loaded */

    uint8_t  *compBuf;
    uint32_t  compCap;

    uint64_t  fileSize;
    uint32_t  currentFrame;      /* frame at current stream position */

    int       lastError;
    char      errMsg[192];

    uint64_t  statSeeks;
    uint64_t  statChunksLoaded;
} dchunk_reader_t;

/* Opens and validates the container: reads the header and the trailing
   index.  If the trailer/index is missing or damaged (e.g. recording was
   interrupted and the last chunk is partial), falls back to scanning the
   chunk chain and exposes the complete prefix as a recovered index.
   Returns DCHUNK_ERR_MAGIC when the file is not a DCHUNK container. */
int DChunk_ReaderOpen(dchunk_reader_t *r, const dchunk_io_t *io);

/* Stream read over the concatenated decompressed chunk bytes, matching
   the legacy demo byte stream.  Returns bytes read (may be short at EOF
   or after a chunk failure; inspect DChunk_GetError). */
int DChunk_Read(dchunk_reader_t *r, void *buf, size_t len);

/* Random access: binary-searches the index by startFrame, loads and
   verifies exactly one chunk, then positions the stream at the first
   framed record whose sequence is >= frame.  Returns DCHUNK_OK or an
   error code (DCHUNK_ERR_CORRUPT/MISSING/TRUNCATED ...). */
int DChunk_SeekFrame(dchunk_reader_t *r, uint32_t frame);

/* Random access to a specific index entry/chunk; positions at chunk start. */
int DChunk_SeekIndex(dchunk_reader_t *r, uint32_t indexPosition);

/* Loads the chunk at index position without moving the stream position
   beyond the chunk start. */
int DChunk_LoadIndex(dchunk_reader_t *r, uint32_t indexPosition);

void DChunk_ReaderClose(dchunk_reader_t *r);

int          DChunk_GetError(const dchunk_reader_t *r);
const char  *DChunk_ErrorString(int code);
const char  *DChunk_ReaderErrorString(const dchunk_reader_t *r);
uint32_t     DChunk_Crc32(const void *data, uint32_t len);
int          DChunk_IsMagic(const void *first4Bytes);

#ifdef __cplusplus
}
#endif

#endif /* DCHUNK_H */
