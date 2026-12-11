#include "ac_evidence.h"

#include <stdlib.h>
#include <string.h>

#define AC_EV_MANIFEST_MAGIC "ACMF"
#define AC_EV_CHAIN_DOMAIN "AC-EVIDENCE-SEGMENT-CHAIN-V1"
#define AC_EV_SHA256_DIGEST_SIZE 32u
#define AC_EV_SHA256_BLOCK_SIZE 64u

const char *AcEv_StatusName(AcEvStatus status)
{
    switch (status) {
    case AC_EV_OK:
        return "ok";
    case AC_EV_INVALID_ARGUMENT:
        return "invalid argument";
    case AC_EV_NOMEM:
        return "out of memory";
    case AC_EV_TOO_LARGE:
        return "payload too large";
    case AC_EV_BUSY:
        return "segment is full";
    case AC_EV_DUPLICATE:
        return "duplicate";
    case AC_EV_CONFLICT:
        return "conflicting evidence";
    case AC_EV_NOT_FOUND:
        return "not found";
    case AC_EV_TAMPERED:
        return "evidence verification failed";
    case AC_EV_GAP:
        return "evidence gap";
    case AC_EV_UNSUPPORTED:
        return "unsupported";
    }
    return "unknown";
}

static uint32_t ac_ev_rotr32(uint32_t value, int amount)
{
    return (value >> amount) | (value << (32 - amount));
}

static uint32_t ac_ev_load_be32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static void ac_ev_store_be32(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}

static void ac_ev_store_be64(uint8_t *data, uint64_t value)
{
    data[0] = (uint8_t)(value >> 56);
    data[1] = (uint8_t)(value >> 48);
    data[2] = (uint8_t)(value >> 40);
    data[3] = (uint8_t)(value >> 32);
    data[4] = (uint8_t)(value >> 24);
    data[5] = (uint8_t)(value >> 16);
    data[6] = (uint8_t)(value >> 8);
    data[7] = (uint8_t)value;
}

static uint64_t ac_ev_load_be64(const uint8_t *data)
{
    return ((uint64_t)data[0] << 56) | ((uint64_t)data[1] << 48) |
           ((uint64_t)data[2] << 40) | ((uint64_t)data[3] << 32) |
           ((uint64_t)data[4] << 24) | ((uint64_t)data[5] << 16) |
           ((uint64_t)data[6] << 8) | (uint64_t)data[7];
}

typedef struct AcEvSha256Context {
    uint32_t state[8];
    uint8_t block[64];
    size_t block_length;
    uint64_t total_length;
} AcEvSha256Context;

static void ac_ev_sha256_compress(uint32_t state[8], const uint8_t block[64])
{
    static const uint32_t constants[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t words[64];
    uint32_t a, b, c, d, e, f, g, h;
    size_t index;

    for (index = 0; index < 16; ++index)
        words[index] = ac_ev_load_be32(block + index * 4);
    for (index = 16; index < 64; ++index) {
        uint32_t x = words[index - 15];
        uint32_t y = words[index - 2];
        uint32_t s0 = ac_ev_rotr32(x, 7) ^ ac_ev_rotr32(x, 18) ^ (x >> 3);
        uint32_t s1 = ac_ev_rotr32(y, 17) ^ ac_ev_rotr32(y, 19) ^ (y >> 10);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }

    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];

    for (index = 0; index < 64; ++index) {
        uint32_t sum1 = ac_ev_rotr32(e, 6) ^ ac_ev_rotr32(e, 11) ^
                        ac_ev_rotr32(e, 25);
        uint32_t choose = (e & f) ^ (~e & g);
        uint32_t temp1 = h + sum1 + choose + constants[index] + words[index];
        uint32_t sum0 = ac_ev_rotr32(a, 2) ^ ac_ev_rotr32(a, 13) ^
                        ac_ev_rotr32(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = sum0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static void ac_ev_sha256_init(AcEvSha256Context *context)
{
    context->state[0] = 0x6a09e667u;
    context->state[1] = 0xbb67ae85u;
    context->state[2] = 0x3c6ef372u;
    context->state[3] = 0xa54ff53au;
    context->state[4] = 0x510e527fu;
    context->state[5] = 0x9b05688cu;
    context->state[6] = 0x1f83d9abu;
    context->state[7] = 0x5be0cd19u;
    context->block_length = 0;
    context->total_length = 0;
}

static void ac_ev_sha256_update(AcEvSha256Context *context, const uint8_t *data,
                               size_t length)
{
    size_t offset = 0;

    context->total_length += length;
    if (context->block_length > 0) {
        size_t needed = AC_EV_SHA256_BLOCK_SIZE - context->block_length;
        size_t copy_length = length < needed ? length : needed;
        memcpy(context->block + context->block_length, data, copy_length);
        context->block_length += copy_length;
        offset += copy_length;
        if (context->block_length == AC_EV_SHA256_BLOCK_SIZE) {
            ac_ev_sha256_compress(context->state, context->block);
            context->block_length = 0;
        }
    }

    while (offset + AC_EV_SHA256_BLOCK_SIZE <= length) {
        ac_ev_sha256_compress(context->state, data + offset);
        offset += AC_EV_SHA256_BLOCK_SIZE;
    }

    if (offset < length) {
        memcpy(context->block, data + offset, length - offset);
        context->block_length = length - offset;
    }
}

static void ac_ev_sha256_final(AcEvSha256Context *context, AcEvHash digest)
{
    uint64_t bit_length = context->total_length * 8u;
    size_t padding_length;
    uint8_t padding[AC_EV_SHA256_BLOCK_SIZE * 2];

    memset(padding, 0, sizeof(padding));
    padding[0] = 0x80;
    if (context->block_length <= 55)
        padding_length = 56 - context->block_length;
    else
        padding_length = 120 - context->block_length;
    ac_ev_store_be64(padding + padding_length, bit_length);
    ac_ev_sha256_update(context, padding, padding_length + 8);

    for (size_t index = 0; index < 8; ++index)
        ac_ev_store_be32(digest + index * 4, context->state[index]);
}

void AcEv_Sha256(const uint8_t *data, size_t length, AcEvHash digest)
{
    AcEvSha256Context context;
    ac_ev_sha256_init(&context);
    if (length != 0 && data == NULL)
        return;
    ac_ev_sha256_update(&context, data, length);
    ac_ev_sha256_final(&context, digest);
}

void AcEv_HmacSha256(const uint8_t *key, size_t key_length,
                     const uint8_t *data, size_t length, AcEvHash mac)
{
    uint8_t key_block[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    AcEvSha256Context context;
    AcEvHash inner_digest;
    size_t index;

    memset(key_block, 0, sizeof(key_block));
    if (key_length > sizeof(key_block))
        AcEv_Sha256(key, key_length, key_block);
    else if (key_length != 0 && key != NULL)
        memcpy(key_block, key, key_length);

    for (index = 0; index < sizeof(key_block); ++index) {
        ipad[index] = key_block[index] ^ 0x36u;
        opad[index] = key_block[index] ^ 0x5cu;
    }

    ac_ev_sha256_init(&context);
    ac_ev_sha256_update(&context, ipad, sizeof(ipad));
    ac_ev_sha256_update(&context, data, length);
    ac_ev_sha256_final(&context, inner_digest);

    ac_ev_sha256_init(&context);
    ac_ev_sha256_update(&context, opad, sizeof(opad));
    ac_ev_sha256_update(&context, inner_digest, sizeof(inner_digest));
    ac_ev_sha256_final(&context, mac);
}

int AcEv_ConstantTimeEqual(const AcEvHash left, const AcEvHash right)
{
    uint8_t difference = 0;
    size_t index;

    if (left == NULL || right == NULL)
        return 0;
    for (index = 0; index < AC_EV_HASH_SIZE; ++index)
        difference |= (uint8_t)(left[index] ^ right[index]);
    return difference == 0;
}

typedef struct AcEvWriter {
    uint8_t *data;
    size_t length;
    size_t capacity;
    int failed;
    int owns_data;
} AcEvWriter;

typedef struct AcEvReader {
    const uint8_t *data;
    size_t length;
    size_t position;
    int failed;
} AcEvReader;

static void ac_ev_writer_init(AcEvWriter *writer)
{
    memset(writer, 0, sizeof(*writer));
    writer->owns_data = 1;
}

static void ac_ev_writer_init_fixed(AcEvWriter *writer, uint8_t *buffer,
                                    size_t capacity)
{
    memset(writer, 0, sizeof(*writer));
    writer->data = buffer;
    writer->capacity = capacity;
    writer->owns_data = 0;
}

static int ac_ev_writer_reserve(AcEvWriter *writer, size_t extra)
{
    size_t required;
    size_t new_capacity;
    uint8_t *grown;

    if (writer->failed)
        return 0;
    if (extra > SIZE_MAX - writer->length) {
        writer->failed = 1;
        return 0;
    }
    required = writer->length + extra;
    if (required <= writer->capacity)
        return 1;
    if (!writer->owns_data) {
        writer->failed = 1;
        return 0;
    }

    new_capacity = writer->capacity ? writer->capacity : 128;
    while (new_capacity < required) {
        if (new_capacity > SIZE_MAX / 2) {
            new_capacity = required;
            break;
        }
        new_capacity *= 2;
    }
    grown = (uint8_t *)realloc(writer->data, new_capacity);
    if (grown == NULL) {
        writer->failed = 1;
        return 0;
    }
    writer->data = grown;
    writer->capacity = new_capacity;
    return 1;
}

static void ac_ev_writer_write(AcEvWriter *writer, const void *data,
                              size_t length)
{
    if (length == 0)
        return;
    if (data == NULL || !ac_ev_writer_reserve(writer, length))
        return;
    memcpy(writer->data + writer->length, data, length);
    writer->length += length;
}

static void ac_ev_writer_u16(AcEvWriter *writer, uint16_t value)
{
    uint8_t bytes[2] = { (uint8_t)(value >> 8), (uint8_t)(value & 0xffu) };
    ac_ev_writer_write(writer, bytes, sizeof(bytes));
}

static void ac_ev_writer_u32(AcEvWriter *writer, uint32_t value)
{
    uint8_t bytes[4];
    ac_ev_store_be32(bytes, value);
    ac_ev_writer_write(writer, bytes, sizeof(bytes));
}

static void ac_ev_writer_u64(AcEvWriter *writer, uint64_t value)
{
    uint8_t bytes[8];
    ac_ev_store_be64(bytes, value);
    ac_ev_writer_write(writer, bytes, sizeof(bytes));
}

static int ac_ev_writer_hash(AcEvWriter *writer, const AcEvHash hash)
{
    ac_ev_writer_write(writer, hash, AC_EV_HASH_SIZE);
    return !writer->failed;
}

static uint8_t *ac_ev_writer_detach(AcEvWriter *writer, size_t *length)
{
    uint8_t *result;

    if (writer->failed || writer->data == NULL) {
        free(writer->data);
        memset(writer, 0, sizeof(*writer));
        return NULL;
    }
    result = (uint8_t *)realloc(writer->data, writer->length ? writer->length : 1);
    if (result == NULL) {
        free(writer->data);
        memset(writer, 0, sizeof(*writer));
        return NULL;
    }
    *length = writer->length;
    memset(writer, 0, sizeof(*writer));
    return result;
}

static void ac_ev_writer_free(AcEvWriter *writer)
{
    if (writer->owns_data)
        free(writer->data);
    memset(writer, 0, sizeof(*writer));
}

static int ac_ev_reader_read(AcEvReader *reader, void *destination, size_t length)
{
    if (reader->failed || length > reader->length - reader->position) {
        reader->failed = 1;
        return 0;
    }
    memcpy(destination, reader->data + reader->position, length);
    reader->position += length;
    return 1;
}

static int ac_ev_reader_u16(AcEvReader *reader, uint16_t *value)
{
    uint8_t bytes[2];
    if (!ac_ev_reader_read(reader, bytes, sizeof(bytes)))
        return 0;
    *value = (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
    return 1;
}

static int ac_ev_reader_u32(AcEvReader *reader, uint32_t *value)
{
    uint8_t bytes[4];
    if (!ac_ev_reader_read(reader, bytes, sizeof(bytes)))
        return 0;
    *value = ac_ev_load_be32(bytes);
    return 1;
}

static int ac_ev_reader_u64(AcEvReader *reader, uint64_t *value)
{
    uint8_t bytes[8];
    if (!ac_ev_reader_read(reader, bytes, sizeof(bytes)))
        return 0;
    *value = ac_ev_load_be64(bytes);
    return 1;
}

static int ac_ev_reader_hash(AcEvReader *reader, AcEvHash hash)
{
    return ac_ev_reader_read(reader, hash, AC_EV_HASH_SIZE);
}

static int ac_ev_write_record_body(AcEvWriter *writer, const AcEvRecord *record)
{
    if (record == NULL || record->payload_length > AC_EV_MAX_PAYLOAD_SIZE)
        return 0;

    ac_ev_writer_write(writer, AC_EV_RECORD_MAGIC, 4);
    ac_ev_writer_u16(writer, AC_EV_FORMAT_VERSION);
    ac_ev_writer_u64(writer, record->stream_id);
    ac_ev_writer_u64(writer, record->player_id);
    ac_ev_writer_u32(writer, record->server_id);
    ac_ev_writer_u32(writer, record->frame_index);
    ac_ev_writer_u64(writer, record->sequence);
    ac_ev_writer_u64(writer, record->time_ns);
    ac_ev_writer_u64(writer, record->monotonic_ns);
    ac_ev_writer_u16(writer, record->type);
    ac_ev_writer_u16(writer, record->flags);
    ac_ev_writer_u32(writer, record->payload_length);
    ac_ev_writer_write(writer, record->payload, record->payload_length);
    return !writer->failed;
}

AcEvStatus AcEv_Record_Finalize(AcEvRecord *record)
{
    AcEvWriter writer;
    AcEvHash digest;
    uint8_t body[512];

    if (record == NULL || record->payload_length > AC_EV_MAX_PAYLOAD_SIZE)
        return AC_EV_INVALID_ARGUMENT;
    ac_ev_writer_init_fixed(&writer, body, sizeof(body));
    if (!ac_ev_write_record_body(&writer, record)) {
        ac_ev_writer_free(&writer);
        return AC_EV_TOO_LARGE;
    }
    AcEv_Sha256(writer.data, writer.length, digest);
    memcpy(record->record_hash, digest, AC_EV_HASH_SIZE);
    ac_ev_writer_free(&writer);
    return AC_EV_OK;
}

AcEvStatus AcEv_Record_Verify(const AcEvRecord *record)
{
    AcEvWriter writer;
    AcEvHash expected;
    uint8_t body[512];

    if (record == NULL || record->payload_length > AC_EV_MAX_PAYLOAD_SIZE)
        return AC_EV_INVALID_ARGUMENT;
    ac_ev_writer_init_fixed(&writer, body, sizeof(body));
    if (!ac_ev_write_record_body(&writer, record)) {
        ac_ev_writer_free(&writer);
        return AC_EV_TOO_LARGE;
    }
    AcEv_Sha256(writer.data, writer.length, expected);
    ac_ev_writer_free(&writer);
    return AcEv_ConstantTimeEqual(expected, record->record_hash) ? AC_EV_OK :
                                                                   AC_EV_TAMPERED;
}

AcEvStatus AcEv_Record_Encode(const AcEvRecord *record, uint8_t **encoded,
                            size_t *encoded_length)
{
    AcEvWriter writer;
    size_t length = 0;
    uint8_t *result;

    if (record == NULL || encoded == NULL || encoded_length == NULL)
        return AC_EV_INVALID_ARGUMENT;
    ac_ev_writer_init(&writer);
    if (!ac_ev_write_record_body(&writer, record)) {
        ac_ev_writer_free(&writer);
        return AC_EV_TOO_LARGE;
    }
    ac_ev_writer_hash(&writer, record->record_hash);
    result = ac_ev_writer_detach(&writer, &length);
    if (result == NULL)
        return AC_EV_NOMEM;
    *encoded = result;
    *encoded_length = length;
    return AC_EV_OK;
}

static int ac_ev_read_record(AcEvReader *reader, AcEvRecord *record)
{
    uint8_t magic[4];
    uint16_t version;
    uint16_t type;
    uint16_t flags;
    uint32_t payload_length;
    AcEvStatus verification;

    if (!ac_ev_reader_read(reader, magic, sizeof(magic)) ||
        memcmp(magic, AC_EV_RECORD_MAGIC, sizeof(magic)) != 0 ||
        !ac_ev_reader_u16(reader, &version) ||
        version != AC_EV_FORMAT_VERSION)
        return 0;

    memset(record, 0, sizeof(*record));
    if (!ac_ev_reader_u64(reader, &record->stream_id) ||
        !ac_ev_reader_u64(reader, &record->player_id) ||
        !ac_ev_reader_u32(reader, &record->server_id) ||
        !ac_ev_reader_u32(reader, &record->frame_index) ||
        !ac_ev_reader_u64(reader, &record->sequence) ||
        !ac_ev_reader_u64(reader, &record->time_ns) ||
        !ac_ev_reader_u64(reader, &record->monotonic_ns) ||
        !ac_ev_reader_u16(reader, &type) ||
        !ac_ev_reader_u16(reader, &flags) ||
        !ac_ev_reader_u32(reader, &payload_length))
        return 0;

    record->type = type;
    record->flags = flags;
    record->payload_length = payload_length;
    if (payload_length > AC_EV_MAX_PAYLOAD_SIZE ||
        !ac_ev_reader_read(reader, record->payload, payload_length) ||
        !ac_ev_reader_hash(reader, record->record_hash))
        return 0;

    verification = AcEv_Record_Verify(record);
    return verification == AC_EV_OK;
}

AcEvStatus AcEv_Record_Decode(const uint8_t *data, size_t length,
                            AcEvRecord *record)
{
    AcEvReader reader;

    if (data == NULL || length == 0 || record == NULL)
        return AC_EV_INVALID_ARGUMENT;
    memset(&reader, 0, sizeof(reader));
    reader.data = data;
    reader.length = length;
    return ac_ev_read_record(&reader, record) ? AC_EV_OK : AC_EV_TAMPERED;
}

void AcEv_Record_Free(AcEvRecord *record)
{
    (void)record;
}

static int ac_ev_write_segment_core(AcEvWriter *writer,
                                    const AcEvSegment *segment)
{
    ac_ev_writer_write(writer, AC_EV_SEGMENT_MAGIC, 4);
    ac_ev_writer_u16(writer, AC_EV_FORMAT_VERSION);
    ac_ev_writer_u64(writer, segment->stream_id);
    ac_ev_writer_u64(writer, segment->player_id);
    ac_ev_writer_u32(writer, segment->server_id);
    ac_ev_writer_u32(writer, segment->segment_index);
    ac_ev_writer_u32(writer, segment->flags);
    ac_ev_writer_u32(writer, segment->record_count);
    ac_ev_writer_u64(writer, segment->sequence_start);
    ac_ev_writer_u64(writer, segment->sequence_end);
    ac_ev_writer_u64(writer, segment->time_start_ns);
    ac_ev_writer_u64(writer, segment->time_end_ns);
    ac_ev_writer_hash(writer, segment->previous_segment_hash);
    ac_ev_writer_hash(writer, segment->chain_root);
    return !writer->failed;
}

static void ac_ev_compute_chain_root(const AcEvSegment *segment,
                                     AcEvHash chain_root)
{
    AcEvHash current;
    uint8_t block[AC_EV_HASH_SIZE * 2];

    AcEv_Sha256((const uint8_t *)AC_EV_CHAIN_DOMAIN,
                strlen(AC_EV_CHAIN_DOMAIN), current);
    for (uint32_t index = 0; index < segment->record_count; ++index) {
        memcpy(block, current, AC_EV_HASH_SIZE);
        memcpy(block + AC_EV_HASH_SIZE, segment->records[index].record_hash,
               AC_EV_HASH_SIZE);
        AcEv_Sha256(block, sizeof(block), current);
    }
    memcpy(chain_root, current, AC_EV_HASH_SIZE);
}

static AcEvStatus ac_ev_compute_segment_hash(const AcEvSegment *segment,
                                             AcEvHash segment_hash)
{
    AcEvWriter writer;

    ac_ev_writer_init(&writer);
    if (!ac_ev_write_segment_core(&writer, segment)) {
        ac_ev_writer_free(&writer);
        return AC_EV_NOMEM;
    }
    AcEv_Sha256(writer.data, writer.length, segment_hash);
    ac_ev_writer_free(&writer);
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_Init(AcEvSegment *segment, uint64_t stream_id,
                            uint64_t player_id, uint32_t server_id,
                            uint32_t segment_index,
                            const AcEvHash previous_segment_hash,
                            uint32_t record_capacity)
{
    if (segment == NULL || record_capacity == 0)
        return AC_EV_INVALID_ARGUMENT;

    memset(segment, 0, sizeof(*segment));
    segment->version = AC_EV_FORMAT_VERSION;
    segment->stream_id = stream_id;
    segment->player_id = player_id;
    segment->server_id = server_id;
    segment->segment_index = segment_index;
    segment->record_capacity = record_capacity;
    if (previous_segment_hash != NULL)
        memcpy(segment->previous_segment_hash, previous_segment_hash,
               AC_EV_HASH_SIZE);
    segment->records = (AcEvRecord *)calloc(record_capacity,
                                           sizeof(AcEvRecord));
    if (segment->records == NULL)
        return AC_EV_NOMEM;
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_AddRecord(AcEvSegment *segment,
                                 const AcEvRecord *record)
{
    AcEvRecord *slot;
    AcEvStatus status;

    if (segment == NULL || record == NULL || segment->records == NULL)
        return AC_EV_INVALID_ARGUMENT;
    if (segment->record_count >= segment->record_capacity)
        return AC_EV_BUSY;
    if (segment->record_count > 0 && record->sequence <= segment->sequence_end)
        return AC_EV_CONFLICT;

    slot = &segment->records[segment->record_count];
    *slot = *record;
    status = AcEv_Record_Finalize(slot);
    if (status != AC_EV_OK)
        return status;

    if (segment->record_count == 0) {
        segment->sequence_start = slot->sequence;
        segment->sequence_end = slot->sequence;
        segment->time_start_ns = slot->time_ns;
        segment->time_end_ns = slot->time_ns;
    } else {
        segment->sequence_end = slot->sequence;
        if (slot->time_ns < segment->time_start_ns)
            segment->time_start_ns = slot->time_ns;
        if (slot->time_ns > segment->time_end_ns)
            segment->time_end_ns = slot->time_ns;
    }
    ++segment->record_count;
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_Seal(AcEvSegment *segment)
{
    AcEvHash expected_hash;
    AcEvStatus status;

    if (segment == NULL || segment->records == NULL || segment->record_count == 0)
        return AC_EV_INVALID_ARGUMENT;

    ac_ev_compute_chain_root(segment, segment->chain_root);
    status = ac_ev_compute_segment_hash(segment, expected_hash);
    if (status != AC_EV_OK)
        return status;
    memcpy(segment->segment_hash, expected_hash, AC_EV_HASH_SIZE);
    memset(segment->receipt, 0, AC_EV_HASH_SIZE);
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_Attest(AcEvSegment *segment, const uint8_t *key,
                              size_t key_length)
{
    AcEvStatus status;

    if (segment == NULL || key == NULL || key_length == 0)
        return AC_EV_INVALID_ARGUMENT;
    if (AcEv_ConstantTimeEqual(segment->segment_hash,
                               (const AcEvHash){0})) {
        status = AcEv_Segment_Seal(segment);
        if (status != AC_EV_OK)
            return status;
    }
    AcEv_HmacSha256(key, key_length, segment->segment_hash, AC_EV_HASH_SIZE,
                    segment->receipt);
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_Verify(const AcEvSegment *segment, const uint8_t *key,
                              size_t key_length, int verify_receipt)
{
    AcEvHash expected_root;
    AcEvHash expected_hash;
    AcEvHash expected_receipt;

    if (segment == NULL || segment->records == NULL ||
        segment->record_count == 0 || segment->record_count >
            segment->record_capacity)
        return AC_EV_INVALID_ARGUMENT;

    for (uint32_t index = 0; index < segment->record_count; ++index) {
        if (AcEv_Record_Verify(&segment->records[index]) != AC_EV_OK)
            return AC_EV_TAMPERED;
    }

    ac_ev_compute_chain_root(segment, expected_root);
    if (!AcEv_ConstantTimeEqual(expected_root, segment->chain_root))
        return AC_EV_TAMPERED;

    if (ac_ev_compute_segment_hash(segment, expected_hash) != AC_EV_OK)
        return AC_EV_NOMEM;
    if (!AcEv_ConstantTimeEqual(expected_hash, segment->segment_hash))
        return AC_EV_TAMPERED;

    if (verify_receipt) {
        if (key == NULL || key_length == 0 ||
            AcEv_ConstantTimeEqual(segment->receipt, (const AcEvHash){0}))
            return AC_EV_TAMPERED;
        AcEv_HmacSha256(key, key_length, segment->segment_hash,
                        AC_EV_HASH_SIZE, expected_receipt);
        if (!AcEv_ConstantTimeEqual(expected_receipt, segment->receipt))
            return AC_EV_TAMPERED;
    }
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_Clone(const AcEvSegment *source, AcEvSegment *target)
{
    if (source == NULL || target == NULL || source->records == NULL)
        return AC_EV_INVALID_ARGUMENT;

    memset(target, 0, sizeof(*target));
    *target = *source;
    target->records = (AcEvRecord *)calloc(source->record_count,
                                           sizeof(AcEvRecord));
    if (target->records == NULL) {
        memset(target, 0, sizeof(*target));
        return AC_EV_NOMEM;
    }
    memcpy(target->records, source->records,
           source->record_count * sizeof(AcEvRecord));
    target->record_capacity = source->record_count;
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_Encode(const AcEvSegment *segment, uint8_t **encoded,
                              size_t *encoded_length)
{
    AcEvWriter writer;
    size_t length = 0;
    uint8_t *result;

    if (segment == NULL || encoded == NULL || encoded_length == NULL)
        return AC_EV_INVALID_ARGUMENT;
    ac_ev_writer_init(&writer);
    if (!ac_ev_write_segment_core(&writer, segment) ||
        !ac_ev_writer_hash(&writer, segment->segment_hash) ||
        !ac_ev_writer_hash(&writer, segment->receipt)) {
        ac_ev_writer_free(&writer);
        return AC_EV_NOMEM;
    }
    for (uint32_t index = 0; index < segment->record_count; ++index) {
        if (!ac_ev_write_record_body(&writer, &segment->records[index]) ||
            !ac_ev_writer_hash(&writer, segment->records[index].record_hash)) {
            ac_ev_writer_free(&writer);
            return AC_EV_TOO_LARGE;
        }
    }
    result = ac_ev_writer_detach(&writer, &length);
    if (result == NULL)
        return AC_EV_NOMEM;
    *encoded = result;
    *encoded_length = length;
    return AC_EV_OK;
}

AcEvStatus AcEv_Segment_Decode(const uint8_t *data, size_t length,
                              AcEvSegment *segment)
{
    AcEvReader reader;
    uint8_t magic[4];
    uint16_t version;
    uint32_t record_count;

    if (data == NULL || length == 0 || segment == NULL)
        return AC_EV_INVALID_ARGUMENT;
    memset(segment, 0, sizeof(*segment));
    memset(&reader, 0, sizeof(reader));
    reader.data = data;
    reader.length = length;

    if (!ac_ev_reader_read(&reader, magic, sizeof(magic)) ||
        memcmp(magic, AC_EV_SEGMENT_MAGIC, sizeof(magic)) != 0 ||
        !ac_ev_reader_u16(&reader, &version) || version != AC_EV_FORMAT_VERSION ||
        !ac_ev_reader_u64(&reader, &segment->stream_id) ||
        !ac_ev_reader_u64(&reader, &segment->player_id) ||
        !ac_ev_reader_u32(&reader, &segment->server_id) ||
        !ac_ev_reader_u32(&reader, &segment->segment_index) ||
        !ac_ev_reader_u32(&reader, &segment->flags) ||
        !ac_ev_reader_u32(&reader, &record_count) ||
        !ac_ev_reader_u64(&reader, &segment->sequence_start) ||
        !ac_ev_reader_u64(&reader, &segment->sequence_end) ||
        !ac_ev_reader_u64(&reader, &segment->time_start_ns) ||
        !ac_ev_reader_u64(&reader, &segment->time_end_ns) ||
        !ac_ev_reader_hash(&reader, segment->previous_segment_hash) ||
        !ac_ev_reader_hash(&reader, segment->chain_root) ||
        !ac_ev_reader_hash(&reader, segment->segment_hash) ||
        !ac_ev_reader_hash(&reader, segment->receipt))
        goto decode_failed;

    segment->version = version;
    segment->record_count = record_count;
    if (record_count == 0 || record_count > 1000000u)
        goto decode_failed;
    segment->records = (AcEvRecord *)calloc(record_count, sizeof(AcEvRecord));
    if (segment->records == NULL)
        return AC_EV_NOMEM;
    segment->record_capacity = record_count;

    for (uint32_t index = 0; index < record_count; ++index) {
        if (!ac_ev_read_record(&reader, &segment->records[index]))
            goto decode_failed;
    }

    if (AcEv_Segment_Verify(segment, NULL, 0, 0) != AC_EV_OK)
        goto decode_failed;
    return AC_EV_OK;

decode_failed:
    AcEv_Segment_Free(segment);
    return AC_EV_TAMPERED;
}

void AcEv_Segment_Free(AcEvSegment *segment)
{
    if (segment == NULL)
        return;
    free(segment->records);
    memset(segment, 0, sizeof(*segment));
}

static int ac_ev_write_manifest_body(AcEvWriter *writer,
                                     const AcEvManifest *manifest)
{
    ac_ev_writer_write(writer, AC_EV_MANIFEST_MAGIC, 4);
    ac_ev_writer_u32(writer, AC_EV_FORMAT_VERSION);
    ac_ev_writer_u64(writer, manifest->bundle_id);
    ac_ev_writer_u64(writer, manifest->player_id);
    ac_ev_writer_u64(writer, manifest->stream_id);
    ac_ev_writer_u32(writer, manifest->source_server_id);
    ac_ev_writer_u32(writer, manifest->target_server_id);
    ac_ev_writer_u64(writer, manifest->transfer_id);
    ac_ev_writer_u64(writer, manifest->created_ns);
    ac_ev_writer_u32(writer, manifest->flags);
    ac_ev_writer_u32(writer, (uint32_t)manifest->reference_count);
    for (size_t index = 0; index < manifest->reference_count; ++index) {
        const AcEvSegmentRef *reference = &manifest->references[index];
        ac_ev_writer_u32(writer, reference->server_id);
        ac_ev_writer_u32(writer, reference->segment_index);
        ac_ev_writer_u32(writer, reference->flags);
        ac_ev_writer_u32(writer, reference->record_count);
        ac_ev_writer_u64(writer, reference->sequence_start);
        ac_ev_writer_u64(writer, reference->sequence_end);
        ac_ev_writer_u64(writer, reference->time_start_ns);
        ac_ev_writer_u64(writer, reference->time_end_ns);
        ac_ev_writer_hash(writer, reference->segment_hash);
        ac_ev_writer_hash(writer, reference->receipt);
    }
    return !writer->failed;
}

AcEvStatus AcEv_Manifest_Init(AcEvManifest *manifest, uint64_t bundle_id,
                             uint64_t player_id, uint64_t stream_id,
                             uint32_t source_server_id,
                             uint32_t target_server_id, uint64_t transfer_id,
                             uint64_t created_ns, uint32_t flags)
{
    if (manifest == NULL)
        return AC_EV_INVALID_ARGUMENT;
    memset(manifest, 0, sizeof(*manifest));
    manifest->version = AC_EV_FORMAT_VERSION;
    manifest->bundle_id = bundle_id;
    manifest->player_id = player_id;
    manifest->stream_id = stream_id;
    manifest->source_server_id = source_server_id;
    manifest->target_server_id = target_server_id;
    manifest->transfer_id = transfer_id;
    manifest->created_ns = created_ns;
    manifest->flags = flags;
    return AC_EV_OK;
}

AcEvStatus AcEv_Manifest_AddSegment(AcEvManifest *manifest,
                                   const AcEvSegment *segment)
{
    AcEvSegmentRef *grown;

    if (manifest == NULL || segment == NULL)
        return AC_EV_INVALID_ARGUMENT;
    if (manifest->reference_count == SIZE_MAX / sizeof(AcEvSegmentRef))
        return AC_EV_TOO_LARGE;
    grown = (AcEvSegmentRef *)realloc(manifest->references,
                                     (manifest->reference_count + 1) *
                                         sizeof(AcEvSegmentRef));
    if (grown == NULL)
        return AC_EV_NOMEM;
    manifest->references = grown;
    AcEvSegmentRef *reference = &manifest->references[manifest->reference_count++];
    memset(reference, 0, sizeof(*reference));
    reference->server_id = segment->server_id;
    reference->segment_index = segment->segment_index;
    reference->flags = segment->flags;
    reference->record_count = segment->record_count;
    reference->sequence_start = segment->sequence_start;
    reference->sequence_end = segment->sequence_end;
    reference->time_start_ns = segment->time_start_ns;
    reference->time_end_ns = segment->time_end_ns;
    memcpy(reference->segment_hash, segment->segment_hash, AC_EV_HASH_SIZE);
    memcpy(reference->receipt, segment->receipt, AC_EV_HASH_SIZE);
    memset(manifest->manifest_hash, 0, AC_EV_HASH_SIZE);
    memset(manifest->manifest_receipt, 0, AC_EV_HASH_SIZE);
    return AC_EV_OK;
}

AcEvStatus AcEv_Manifest_Seal(AcEvManifest *manifest, const uint8_t *key,
                              size_t key_length)
{
    AcEvWriter writer;

    if (manifest == NULL)
        return AC_EV_INVALID_ARGUMENT;
    ac_ev_writer_init(&writer);
    if (!ac_ev_write_manifest_body(&writer, manifest)) {
        ac_ev_writer_free(&writer);
        return AC_EV_NOMEM;
    }
    AcEv_Sha256(writer.data, writer.length, manifest->manifest_hash);
    ac_ev_writer_free(&writer);
    if (key != NULL && key_length != 0)
        AcEv_HmacSha256(key, key_length, manifest->manifest_hash,
                         AC_EV_HASH_SIZE, manifest->manifest_receipt);
    return AC_EV_OK;
}

AcEvStatus AcEv_Manifest_Verify(const AcEvManifest *manifest,
                               const uint8_t *key, size_t key_length)
{
    AcEvWriter writer;
    AcEvHash expected_hash;
    AcEvHash expected_receipt;

    if (manifest == NULL)
        return AC_EV_INVALID_ARGUMENT;
    ac_ev_writer_init(&writer);
    if (!ac_ev_write_manifest_body(&writer, manifest)) {
        ac_ev_writer_free(&writer);
        return AC_EV_NOMEM;
    }
    AcEv_Sha256(writer.data, writer.length, expected_hash);
    ac_ev_writer_free(&writer);
    if (!AcEv_ConstantTimeEqual(expected_hash, manifest->manifest_hash))
        return AC_EV_TAMPERED;
    if (key != NULL && key_length != 0) {
        if (AcEv_ConstantTimeEqual(manifest->manifest_receipt,
                                   (const AcEvHash){0}))
            return AC_EV_TAMPERED;
        AcEv_HmacSha256(key, key_length, manifest->manifest_hash,
                         AC_EV_HASH_SIZE, expected_receipt);
        if (!AcEv_ConstantTimeEqual(expected_receipt,
                                    manifest->manifest_receipt))
            return AC_EV_TAMPERED;
    }
    return AC_EV_OK;
}

AcEvStatus AcEv_Manifest_Encode(const AcEvManifest *manifest, uint8_t **encoded,
                              size_t *encoded_length)
{
    AcEvWriter writer;
    size_t length = 0;
    uint8_t *result;

    if (manifest == NULL || encoded == NULL || encoded_length == NULL)
        return AC_EV_INVALID_ARGUMENT;
    ac_ev_writer_init(&writer);
    if (!ac_ev_write_manifest_body(&writer, manifest) ||
        !ac_ev_writer_hash(&writer, manifest->manifest_hash) ||
        !ac_ev_writer_hash(&writer, manifest->manifest_receipt)) {
        ac_ev_writer_free(&writer);
        return AC_EV_NOMEM;
    }
    result = ac_ev_writer_detach(&writer, &length);
    if (result == NULL)
        return AC_EV_NOMEM;
    *encoded = result;
    *encoded_length = length;
    return AC_EV_OK;
}

AcEvStatus AcEv_Manifest_Decode(const uint8_t *data, size_t length,
                               AcEvManifest *manifest)
{
    AcEvReader reader;
    uint8_t magic[4];
    uint32_t version;
    uint32_t reference_count;

    if (data == NULL || length == 0 || manifest == NULL)
        return AC_EV_INVALID_ARGUMENT;
    memset(manifest, 0, sizeof(*manifest));
    memset(&reader, 0, sizeof(reader));
    reader.data = data;
    reader.length = length;

    if (!ac_ev_reader_read(&reader, magic, sizeof(magic)) ||
        memcmp(magic, AC_EV_MANIFEST_MAGIC, sizeof(magic)) != 0 ||
        !ac_ev_reader_u32(&reader, &version) ||
        version != AC_EV_FORMAT_VERSION ||
        !ac_ev_reader_u64(&reader, &manifest->bundle_id) ||
        !ac_ev_reader_u64(&reader, &manifest->player_id) ||
        !ac_ev_reader_u64(&reader, &manifest->stream_id) ||
        !ac_ev_reader_u32(&reader, &manifest->source_server_id) ||
        !ac_ev_reader_u32(&reader, &manifest->target_server_id) ||
        !ac_ev_reader_u64(&reader, &manifest->transfer_id) ||
        !ac_ev_reader_u64(&reader, &manifest->created_ns) ||
        !ac_ev_reader_u32(&reader, &manifest->flags) ||
        !ac_ev_reader_u32(&reader, &reference_count))
        goto manifest_failed;

    manifest->version = version;
    manifest->reference_count = reference_count;
    if (reference_count > 1000000u)
        goto manifest_failed;
    if (reference_count != 0) {
        manifest->references = (AcEvSegmentRef *)calloc(
            reference_count, sizeof(AcEvSegmentRef));
        if (manifest->references == NULL)
            return AC_EV_NOMEM;
    }
    for (uint32_t index = 0; index < reference_count; ++index) {
        AcEvSegmentRef *reference = &manifest->references[index];
        if (!ac_ev_reader_u32(&reader, &reference->server_id) ||
            !ac_ev_reader_u32(&reader, &reference->segment_index) ||
            !ac_ev_reader_u32(&reader, &reference->flags) ||
            !ac_ev_reader_u32(&reader, &reference->record_count) ||
            !ac_ev_reader_u64(&reader, &reference->sequence_start) ||
            !ac_ev_reader_u64(&reader, &reference->sequence_end) ||
            !ac_ev_reader_u64(&reader, &reference->time_start_ns) ||
            !ac_ev_reader_u64(&reader, &reference->time_end_ns) ||
            !ac_ev_reader_hash(&reader, reference->segment_hash) ||
            !ac_ev_reader_hash(&reader, reference->receipt))
            goto manifest_failed;
    }
    if (!ac_ev_reader_hash(&reader, manifest->manifest_hash) ||
        !ac_ev_reader_hash(&reader, manifest->manifest_receipt))
        goto manifest_failed;

    if (AcEv_Manifest_Verify(manifest, NULL, 0) != AC_EV_OK)
        goto manifest_failed;
    return AC_EV_OK;

manifest_failed:
    AcEv_Manifest_Free(manifest);
    return AC_EV_TAMPERED;
}

void AcEv_Manifest_Free(AcEvManifest *manifest)
{
    if (manifest == NULL)
        return;
    free(manifest->references);
    memset(manifest, 0, sizeof(*manifest));
}

AcEvStatus AcEv_Bundle_Encode(const AcEvManifest *manifest,
                             const AcEvSegment *segments, size_t segment_count,
                             uint8_t **encoded, size_t *encoded_length)
{
    AcEvWriter writer;
    uint8_t *manifest_bytes = NULL;
    size_t manifest_length = 0;
    size_t length = 0;
    uint8_t *result;

    if (manifest == NULL || encoded == NULL || encoded_length == NULL ||
        (segment_count != 0 && segments == NULL))
        return AC_EV_INVALID_ARGUMENT;
    if (AcEv_Manifest_Encode(manifest, &manifest_bytes, &manifest_length) !=
        AC_EV_OK)
        return AC_EV_NOMEM;

    ac_ev_writer_init(&writer);
    ac_ev_writer_write(&writer, AC_EV_BUNDLE_MAGIC, 4);
    ac_ev_writer_u16(&writer, AC_EV_FORMAT_VERSION);
    ac_ev_writer_u32(&writer, (uint32_t)segment_count);
    for (size_t index = 0; index < segment_count; ++index) {
        uint8_t *segment_bytes = NULL;
        size_t segment_length = 0;
        if (AcEv_Segment_Encode(&segments[index], &segment_bytes,
                                &segment_length) != AC_EV_OK) {
            free(manifest_bytes);
            ac_ev_writer_free(&writer);
            return AC_EV_NOMEM;
        }
        ac_ev_writer_u32(&writer, (uint32_t)segment_length);
        ac_ev_writer_write(&writer, segment_bytes, segment_length);
        free(segment_bytes);
    }
    ac_ev_writer_u32(&writer, (uint32_t)manifest_length);
    ac_ev_writer_write(&writer, manifest_bytes, manifest_length);
    free(manifest_bytes);

    result = ac_ev_writer_detach(&writer, &length);
    if (result == NULL)
        return AC_EV_NOMEM;
    *encoded = result;
    *encoded_length = length;
    return AC_EV_OK;
}

AcEvStatus AcEv_Bundle_Decode(const uint8_t *data, size_t length,
                              AcEvBundle *bundle)
{
    AcEvReader reader;
    uint8_t magic[4];
    uint16_t version;
    uint32_t segment_count;
    uint32_t chunk_length;

    if (data == NULL || length == 0 || bundle == NULL)
        return AC_EV_INVALID_ARGUMENT;
    memset(bundle, 0, sizeof(*bundle));
    memset(&reader, 0, sizeof(reader));
    reader.data = data;
    reader.length = length;

    if (!ac_ev_reader_read(&reader, magic, sizeof(magic)) ||
        memcmp(magic, AC_EV_BUNDLE_MAGIC, sizeof(magic)) != 0 ||
        !ac_ev_reader_u16(&reader, &version) ||
        version != AC_EV_FORMAT_VERSION ||
        !ac_ev_reader_u32(&reader, &segment_count))
        goto bundle_failed;
    if (segment_count > 1000000u)
        goto bundle_failed;

    bundle->segment_count = segment_count;
    if (segment_count != 0) {
        bundle->segments = (AcEvSegment *)calloc(segment_count,
                                                 sizeof(AcEvSegment));
        if (bundle->segments == NULL)
            return AC_EV_NOMEM;
    }

    for (uint32_t index = 0; index < segment_count; ++index) {
        if (!ac_ev_reader_u32(&reader, &chunk_length) ||
            chunk_length > reader.length - reader.position)
            goto bundle_failed;
        if (AcEv_Segment_Decode(reader.data + reader.position, chunk_length,
                                &bundle->segments[index]) != AC_EV_OK)
            goto bundle_failed;
        reader.position += chunk_length;
    }

    if (!ac_ev_reader_u32(&reader, &chunk_length) ||
        chunk_length > reader.length - reader.position)
        goto bundle_failed;
    if (AcEv_Manifest_Decode(reader.data + reader.position, chunk_length,
                             &bundle->manifest) != AC_EV_OK)
        goto bundle_failed;
    return AC_EV_OK;

bundle_failed:
    AcEv_Bundle_Free(bundle);
    return AC_EV_TAMPERED;
}

void AcEv_Bundle_Free(AcEvBundle *bundle)
{
    if (bundle == NULL)
        return;
    for (size_t index = 0; index < bundle->segment_count; ++index)
        AcEv_Segment_Free(&bundle->segments[index]);
    free(bundle->segments);
    AcEv_Manifest_Free(&bundle->manifest);
    memset(bundle, 0, sizeof(*bundle));
}

static int ac_ev_compare_u64(const void *left, const void *right)
{
    uint64_t left_value = *(const uint64_t *)left;
    uint64_t right_value = *(const uint64_t *)right;
    if (left_value < right_value)
        return -1;
    if (left_value > right_value)
        return 1;
    return 0;
}

static int ac_ev_compare_u32(const void *left, const void *right)
{
    uint32_t left_value = *(const uint32_t *)left;
    uint32_t right_value = *(const uint32_t *)right;
    if (left_value < right_value)
        return -1;
    if (left_value > right_value)
        return 1;
    return 0;
}

static int ac_ev_compare_ranges(const void *left, const void *right)
{
    const AcEvSequenceRange *left_range = (const AcEvSequenceRange *)left;
    const AcEvSequenceRange *right_range = (const AcEvSequenceRange *)right;
    if (left_range->start < right_range->start)
        return -1;
    if (left_range->start > right_range->start)
        return 1;
    if (left_range->end < right_range->end)
        return -1;
    if (left_range->end > right_range->end)
        return 1;
    return 0;
}

static AcEvStatus ac_ev_append_range(AcEvSequenceRange **ranges,
                                     size_t *count, uint64_t start,
                                     uint64_t end)
{
    AcEvSequenceRange *grown;

    if (start > end)
        return AC_EV_INVALID_ARGUMENT;
    grown = (AcEvSequenceRange *)realloc(*ranges,
                                         (*count + 1) * sizeof(*grown));
    if (grown == NULL)
        return AC_EV_NOMEM;
    *ranges = grown;
    (*ranges)[*count].start = start;
    (*ranges)[*count].end = end;
    ++*count;
    return AC_EV_OK;
}

static AcEvStatus ac_ev_add_missing_ranges(
    uint64_t expected_start, uint64_t expected_end,
    const AcEvSequenceRange *observed, size_t observed_count,
    AcEvSequenceRange **missing, size_t *missing_count)
{
    uint64_t cursor = expected_start;

    for (size_t index = 0; index < observed_count; ++index) {
        uint64_t observed_start = observed[index].start;
        uint64_t observed_end = observed[index].end;

        if (observed_end < cursor)
            continue;
        if (observed_start > expected_end)
            break;
        if (observed_start > cursor) {
            AcEvStatus status = ac_ev_append_range(
                missing, missing_count, cursor, observed_start - 1);
            if (status != AC_EV_OK)
                return status;
        }
        if (observed_end >= cursor) {
            if (observed_end == UINT64_MAX) {
                cursor = UINT64_MAX;
                break;
            }
            cursor = observed_end + 1;
        }
        if (cursor > expected_end)
            break;
    }
    if (cursor <= expected_end)
        return ac_ev_append_range(missing, missing_count, cursor,
                                  expected_end);
    return AC_EV_OK;
}

static AcEvStatus ac_ev_build_observed_runs(const uint64_t *sequences,
                                          size_t count,
                                          AcEvSequenceRange **runs,
                                          size_t *run_count, int *duplicate)
{
    uint64_t *sorted;

    *duplicate = 0;
    *runs = NULL;
    *run_count = 0;
    if (count == 0)
        return AC_EV_OK;

    sorted = (uint64_t *)malloc(count * sizeof(uint64_t));
    if (sorted == NULL)
        return AC_EV_NOMEM;
    memcpy(sorted, sequences, count * sizeof(uint64_t));
    qsort(sorted, count, sizeof(uint64_t), ac_ev_compare_u64);

    uint64_t start = sorted[0];
    uint64_t end = sorted[0];
    for (size_t index = 1; index < count; ++index) {
        if (sorted[index] == end) {
            *duplicate = 1;
        } else if (end != UINT64_MAX && sorted[index] == end + 1) {
            end = sorted[index];
        } else {
            AcEvStatus status = ac_ev_append_range(runs, run_count, start, end);
            if (status != AC_EV_OK) {
                free(sorted);
                return status;
            }
            start = sorted[index];
            end = sorted[index];
        }
    }
    AcEvStatus status = ac_ev_append_range(runs, run_count, start, end);
    free(sorted);
    return status;
}

static size_t ac_ev_merge_ranges(AcEvSequenceRange *ranges, size_t count)
{
    size_t write_index = 0;

    if (count == 0)
        return 0;
    qsort(ranges, count, sizeof(AcEvSequenceRange), ac_ev_compare_ranges);
    for (size_t index = 0; index < count; ++index) {
        if (write_index == 0 ||
            ranges[index].start > ranges[write_index - 1].end + 1) {
            ranges[write_index++] = ranges[index];
        } else if (ranges[index].end > ranges[write_index - 1].end) {
            ranges[write_index - 1].end = ranges[index].end;
        }
    }
    return write_index;
}

static AcEvStatus ac_ev_verify_collection(
    const AcEvSegment * const *segments, size_t segment_count,
    const AcEvManifest *manifest, const uint8_t *segment_key,
    size_t segment_key_length, const uint8_t *manifest_key,
    size_t manifest_key_length, AcEvVerifyReport *report)
{
    uint64_t *sequences = NULL;
    AcEvSequenceRange *observed_runs = NULL;
    AcEvSequenceRange *expected_sequence_ranges = NULL;
    AcEvSequenceRange *expected_segment_ranges = NULL;
    AcEvSequenceRange *observed_segment_ranges = NULL;
    uint32_t *segment_indexes = NULL;
    size_t sequence_count = 0;
    size_t segment_index_count = 0;
    size_t observed_run_count = 0;
    size_t expected_sequence_count = 0;
    size_t expected_segment_count = 0;
    size_t observed_segment_count = 0;
    int duplicate_sequences = 0;
    AcEvStatus status = AC_EV_OK;

    memset(report, 0, sizeof(*report));
    report->records_valid = 1;
    report->segment_hashes_valid = 1;
    report->chain_roots_valid = 1;
    report->segment_receipts_valid = 1;
    report->manifest_valid = 1;
    report->timeline_complete = 1;
    report->no_duplicate_sequences = 1;
    report->time_first_ns = UINT64_MAX;

    for (size_t segment_index = 0; segment_index < segment_count;
         ++segment_index) {
        const AcEvSegment *segment = segments[segment_index];
        AcEvHash expected_receipt;

        report->segment_count++;
        report->record_count += segment->record_count;
        if (AcEv_Segment_Verify(segment, NULL, 0, 0) != AC_EV_OK) {
            report->segment_hashes_valid = 0;
            report->chain_roots_valid = 0;
        }
        for (uint32_t record_index = 0;
             record_index < segment->record_count; ++record_index) {
            const AcEvRecord *record = &segment->records[record_index];
            if (AcEv_Record_Verify(record) != AC_EV_OK)
                report->records_valid = 0;
            if (report->record_count != 0 && sequence_count == 0)
                report->sequence_first = record->sequence;
            sequences = (uint64_t *)realloc(sequences,
                                             (sequence_count + 1) *
                                                 sizeof(uint64_t));
            if (sequences == NULL) {
                status = AC_EV_NOMEM;
                goto cleanup;
            }
            sequences[sequence_count++] = record->sequence;
            if (record->time_ns < report->time_first_ns)
                report->time_first_ns = record->time_ns;
            if (record->time_ns > report->time_last_ns)
                report->time_last_ns = record->time_ns;
        }

        if (segment_key != NULL && segment_key_length != 0) {
            AcEv_HmacSha256(segment_key, segment_key_length,
                            segment->segment_hash, AC_EV_HASH_SIZE,
                            expected_receipt);
            if (!AcEv_ConstantTimeEqual(expected_receipt, segment->receipt))
                report->segment_receipts_valid = 0;
        }

        segment_indexes = (uint32_t *)realloc(
            segment_indexes, (segment_index_count + 1) * sizeof(uint32_t));
        if (segment_indexes == NULL) {
            status = AC_EV_NOMEM;
            goto cleanup;
        }
        segment_indexes[segment_index_count++] = segment->segment_index;
    }

    if (sequence_count != 0) {
        uint64_t minimum = UINT64_MAX;
        uint64_t maximum = 0;
        for (size_t index = 0; index < sequence_count; ++index) {
            if (sequences[index] < minimum)
                minimum = sequences[index];
            if (sequences[index] > maximum)
                maximum = sequences[index];
        }
        report->sequence_first = minimum;
        report->sequence_last = maximum;
    } else {
        report->time_first_ns = 0;
    }

    status = ac_ev_build_observed_runs(sequences, sequence_count,
                                        &observed_runs,
                                        &observed_run_count,
                                        &duplicate_sequences);
    if (status != AC_EV_OK)
        goto cleanup;
    report->no_duplicate_sequences = !duplicate_sequences;

    if (manifest != NULL) {
        if (AcEv_Manifest_Verify(manifest, manifest_key,
                                 manifest_key_length) != AC_EV_OK)
            report->manifest_valid = 0;

        for (size_t reference_index = 0;
             reference_index < manifest->reference_count;
             ++reference_index) {
            const AcEvSegmentRef *reference = &manifest->references[reference_index];
            const AcEvSegment *found = NULL;
            AcEvSegmentRef *grown_reference;

            for (size_t segment_index = 0; segment_index < segment_count;
                 ++segment_index) {
                if (AcEv_ConstantTimeEqual(
                        segments[segment_index]->segment_hash,
                        reference->segment_hash)) {
                    found = segments[segment_index];
                    break;
                }
            }

            if (found == NULL) {
                grown_reference = (AcEvSegmentRef *)realloc(
                    report->missing_references,
                    (report->missing_reference_count + 1) *
                        sizeof(AcEvSegmentRef));
                if (grown_reference == NULL) {
                    status = AC_EV_NOMEM;
                    goto cleanup;
                }
                report->missing_references = grown_reference;
                report->missing_references[report->missing_reference_count++] =
                    *reference;
            } else if (found->server_id != reference->server_id ||
                       found->segment_index != reference->segment_index ||
                       found->flags != reference->flags ||
                       found->record_count != reference->record_count ||
                       found->sequence_start != reference->sequence_start ||
                       found->sequence_end != reference->sequence_end ||
                       found->time_start_ns != reference->time_start_ns ||
                       found->time_end_ns != reference->time_end_ns ||
                       !AcEv_ConstantTimeEqual(found->receipt,
                                                reference->receipt)) {
                report->manifest_valid = 0;
            }

            if (ac_ev_append_range(&expected_sequence_ranges,
                                   &expected_sequence_count,
                                   reference->sequence_start,
                                   reference->sequence_end) != AC_EV_OK) {
                status = AC_EV_NOMEM;
                goto cleanup;
            }
        }

        for (size_t index = 0; index < manifest->reference_count; ++index) {
            if (ac_ev_append_range(
                    &expected_segment_ranges,
                    &expected_segment_count,
                    manifest->references[index].segment_index,
                    manifest->references[index].segment_index) != AC_EV_OK) {
                status = AC_EV_NOMEM;
                goto cleanup;
            }
        }
    } else if (segment_count != 0) {
        uint32_t minimum = UINT32_MAX;
        uint32_t maximum = 0;
        for (size_t index = 0; index < segment_index_count; ++index) {
            if (segment_indexes[index] < minimum)
                minimum = segment_indexes[index];
            if (segment_indexes[index] > maximum)
                maximum = segment_indexes[index];
        }
        ac_ev_append_range(&expected_segment_ranges,
                           &expected_segment_count, minimum,
                           maximum);
        if (sequence_count != 0) {
            ac_ev_append_range(&expected_sequence_ranges,
                               &expected_sequence_count,
                               report->sequence_first,
                               report->sequence_last);
        }
    }

    if (manifest != NULL) {
        report->missing_sequence_range_count = 0;
        expected_sequence_count =
            ac_ev_merge_ranges(expected_sequence_ranges,
                               expected_sequence_count);
        for (size_t index = 0; index < expected_sequence_count; ++index) {
            if (ac_ev_add_missing_ranges(
                    expected_sequence_ranges[index].start,
                    expected_sequence_ranges[index].end, observed_runs,
                    observed_run_count,
                    &report->missing_sequence_ranges,
                    &report->missing_sequence_range_count) != AC_EV_OK) {
                status = AC_EV_NOMEM;
                goto cleanup;
            }
        }

        report->missing_segment_range_count = 0;
        qsort(segment_indexes, segment_index_count, sizeof(uint32_t),
              ac_ev_compare_u32);
        if (segment_index_count != 0) {
            uint32_t start = segment_indexes[0];
            uint32_t end = segment_indexes[0];
            for (size_t index = 1; index < segment_index_count; ++index) {
                if (segment_indexes[index] == end + 1u) {
                    end = segment_indexes[index];
                } else {
                    ac_ev_append_range(&observed_segment_ranges,
                                       &observed_segment_count, start, end);
                    start = segment_indexes[index];
                    end = segment_indexes[index];
                }
            }
            ac_ev_append_range(&observed_segment_ranges,
                               &observed_segment_count, start, end);
        }
        expected_segment_count =
            ac_ev_merge_ranges(expected_segment_ranges,
                               expected_segment_count);
        for (size_t index = 0; index < expected_segment_count; ++index) {
            ac_ev_add_missing_ranges(
                expected_segment_ranges[index].start,
                expected_segment_ranges[index].end, observed_segment_ranges,
                observed_segment_count, &report->missing_segment_ranges,
                &report->missing_segment_range_count);
        }
    } else {
        qsort(segment_indexes, segment_index_count, sizeof(uint32_t),
              ac_ev_compare_u32);
        if (segment_index_count != 0) {
            uint32_t start = segment_indexes[0];
            uint32_t end = segment_indexes[0];
            for (size_t index = 1; index < segment_index_count; ++index) {
                if (segment_indexes[index] == end + 1u) {
                    end = segment_indexes[index];
                } else {
                    ac_ev_append_range(&observed_segment_ranges,
                                       &observed_segment_count, start, end);
                    start = segment_indexes[index];
                    end = segment_indexes[index];
                }
            }
            ac_ev_append_range(&observed_segment_ranges,
                               &observed_segment_count, start, end);
        }
        if (expected_segment_count != 0) {
            AcEvSequenceRange expected = expected_segment_ranges[0];
            ac_ev_add_missing_ranges(expected.start, expected.end,
                                      observed_segment_ranges,
                                      observed_segment_count,
                                      &report->missing_segment_ranges,
                                      &report->missing_segment_range_count);
        }

        if (expected_sequence_count != 0) {
            AcEvSequenceRange expected = expected_sequence_ranges[0];
            ac_ev_add_missing_ranges(expected.start, expected.end,
                                      observed_runs,
                                      observed_run_count,
                                      &report->missing_sequence_ranges,
                                      &report->missing_sequence_range_count);
        }
    }

    report->timeline_complete =
        report->missing_sequence_range_count == 0 &&
        report->missing_reference_count == 0;

    int cryptographic_valid =
        report->records_valid && report->segment_hashes_valid &&
        report->chain_roots_valid && report->segment_receipts_valid &&
        report->manifest_valid;
    int complete = report->timeline_complete &&
                   report->no_duplicate_sequences &&
                   report->missing_segment_range_count == 0;

    free(sequences);
    free(observed_runs);
    free(expected_sequence_ranges);
    free(expected_segment_ranges);
    free(observed_segment_ranges);
    free(segment_indexes);

    if (!cryptographic_valid)
        return AC_EV_TAMPERED;
    if (!complete)
        return AC_EV_GAP;
    return AC_EV_OK;

cleanup:
    free(sequences);
    free(observed_runs);
    free(expected_sequence_ranges);
    free(expected_segment_ranges);
    free(observed_segment_ranges);
    free(segment_indexes);
    AcEv_VerifyReport_Free(report);
    return status;
}

void AcEv_VerifyReport_Free(AcEvVerifyReport *report)
{
    if (report == NULL)
        return;
    free(report->missing_sequence_ranges);
    free(report->missing_segment_ranges);
    free(report->missing_references);
    memset(report, 0, sizeof(*report));
}

AcEvStatus AcEv_Bundle_Verify(const AcEvBundle *bundle,
                             const uint8_t *segment_key,
                             size_t segment_key_length,
                             const uint8_t *manifest_key,
                             size_t manifest_key_length,
                             AcEvVerifyReport *report)
{
    const AcEvSegment **segments;
    AcEvStatus status;

    if (bundle == NULL || report == NULL)
        return AC_EV_INVALID_ARGUMENT;
    segments = (const AcEvSegment **)malloc(
        (bundle->segment_count ? bundle->segment_count : 1) *
        sizeof(*segments));
    if (segments == NULL)
        return AC_EV_NOMEM;
    for (size_t index = 0; index < bundle->segment_count; ++index)
        segments[index] = &bundle->segments[index];
    status = ac_ev_verify_collection(segments, bundle->segment_count,
                                     &bundle->manifest, segment_key,
                                     segment_key_length, manifest_key,
                                     manifest_key_length, report);
    free(segments);
    return status;
}

struct AcEvCollector {
    AcEvCollectorConfig config;
    uint64_t next_sequence;
    AcEvHash last_segment_hash;
    AcEvSegment current;
    AcEvSegment *completed;
    size_t completed_count;
    size_t completed_capacity;
};

AcEvCollector *AcEv_Collector_Create(const AcEvCollectorConfig *config)
{
    AcEvCollector *collector;
    uint32_t capacity;

    if (config == NULL)
        return NULL;
    capacity = config->segment_record_capacity ?
                   config->segment_record_capacity :
                   AC_EV_DEFAULT_SEGMENT_RECORDS;
    collector = (AcEvCollector *)calloc(1, sizeof(*collector));
    if (collector == NULL)
        return NULL;
    collector->config = *config;
    collector->config.segment_record_capacity = capacity;
    collector->next_sequence = 1;
    if (AcEv_Segment_Init(&collector->current, config->stream_id,
                          config->player_id, config->server_id, 0, NULL,
                          capacity) != AC_EV_OK) {
        free(collector);
        return NULL;
    }
    return collector;
}

void AcEv_Collector_Destroy(AcEvCollector *collector)
{
    if (collector == NULL)
        return;
    AcEv_Segment_Free(&collector->current);
    for (size_t index = 0; index < collector->completed_count; ++index)
        AcEv_Segment_Free(&collector->completed[index]);
    free(collector->completed);
    free(collector);
}

uint64_t AcEv_Collector_NextSequence(const AcEvCollector *collector)
{
    return collector == NULL ? 0 : collector->next_sequence;
}

size_t AcEv_Collector_CompletedCount(const AcEvCollector *collector)
{
    return collector == NULL ? 0 : collector->completed_count;
}

const AcEvSegment *AcEv_Collector_CompletedSegment(const AcEvCollector *collector,
                                                   size_t index)
{
    if (collector == NULL || index >= collector->completed_count)
        return NULL;
    return &collector->completed[index];
}

const AcEvSegment *AcEv_Collector_CompletedSegments(
    const AcEvCollector *collector)
{
    return collector == NULL ? NULL : collector->completed;
}

AcEvStatus AcEv_Collector_RecordFrame(AcEvCollector *collector,
                                     uint32_t frame_index, uint64_t time_ns,
                                     uint64_t monotonic_ns, uint16_t type,
                                     const void *payload,
                                     uint32_t payload_length,
                                     AcEvRecord *output_record)
{
    AcEvRecord record;
    AcEvStatus status;

    if (collector == NULL || payload_length > AC_EV_MAX_PAYLOAD_SIZE ||
        (payload_length != 0 && payload == NULL))
        return AC_EV_INVALID_ARGUMENT;
    if (collector->current.record_count >=
        collector->current.record_capacity)
        return AC_EV_BUSY;

    memset(&record, 0, sizeof(record));
    record.stream_id = collector->config.stream_id;
    record.player_id = collector->config.player_id;
    record.server_id = collector->config.server_id;
    record.frame_index = frame_index;
    record.sequence = collector->next_sequence++;
    record.time_ns = time_ns;
    record.monotonic_ns = monotonic_ns;
    record.type = type;
    record.payload_length = payload_length;
    if (payload_length != 0)
        memcpy(record.payload, payload, payload_length);

    status = AcEv_Segment_AddRecord(&collector->current, &record);
    if (status != AC_EV_OK)
        return status;
    if (output_record != NULL)
        *output_record =
            collector->current.records[collector->current.record_count - 1];
    return AC_EV_OK;
}

static AcEvStatus ac_ev_collector_seal(AcEvCollector *collector,
                                       AcEvSegment **sealed_segment,
                                       uint32_t replacement_server_id)
{
    AcEvSegment *grown;
    uint32_t next_index;
    AcEvHash previous_hash;
    AcEvStatus status;

    if (sealed_segment != NULL)
        *sealed_segment = NULL;
    if (collector->current.record_count == 0)
        return AC_EV_NOT_FOUND;

    status = AcEv_Segment_Seal(&collector->current);
    if (status != AC_EV_OK)
        return status;

    if (collector->completed_count == collector->completed_capacity) {
        size_t new_capacity = collector->completed_capacity ?
                                  collector->completed_capacity * 2 :
                                  16;
        grown = (AcEvSegment *)realloc(collector->completed,
                                        new_capacity * sizeof(*grown));
        if (grown == NULL)
            return AC_EV_NOMEM;
        collector->completed = grown;
        collector->completed_capacity = new_capacity;
    }

    collector->completed[collector->completed_count] = collector->current;
    AcEvSegment *sealed = &collector->completed[collector->completed_count];
    ++collector->completed_count;

    memcpy(previous_hash, sealed->segment_hash, AC_EV_HASH_SIZE);
    memcpy(collector->last_segment_hash, previous_hash, AC_EV_HASH_SIZE);
    next_index = sealed->segment_index + 1u;

    memset(&collector->current, 0, sizeof(collector->current));
    status = AcEv_Segment_Init(&collector->current,
                               collector->config.stream_id,
                               collector->config.player_id,
                               replacement_server_id, next_index,
                               previous_hash,
                               collector->config.segment_record_capacity);
    if (status != AC_EV_OK)
        return status;

    if (sealed_segment != NULL)
        *sealed_segment = sealed;
    return AC_EV_OK;
}

AcEvStatus AcEv_Collector_SealCurrent(AcEvCollector *collector,
                                     AcEvSegment **sealed_segment)
{
    if (collector == NULL)
        return AC_EV_INVALID_ARGUMENT;
    return ac_ev_collector_seal(collector, sealed_segment,
                                collector->config.server_id);
}

AcEvStatus AcEv_Collector_SealIfFull(AcEvCollector *collector,
                                     AcEvSegment **sealed_segment)
{
    if (collector == NULL)
        return AC_EV_INVALID_ARGUMENT;
    if (collector->current.record_count < collector->current.record_capacity) {
        if (sealed_segment != NULL)
            *sealed_segment = NULL;
        return AC_EV_OK;
    }
    return AcEv_Collector_SealCurrent(collector, sealed_segment);
}

AcEvStatus AcEv_Collector_RotateServer(AcEvCollector *collector,
                                      uint32_t new_server_id,
                                      AcEvSegment **sealed_current)
{
    AcEvStatus status;

    if (collector == NULL)
        return AC_EV_INVALID_ARGUMENT;
    status = ac_ev_collector_seal(collector, sealed_current, new_server_id);
    if (status == AC_EV_NOT_FOUND) {
        collector->config.server_id = new_server_id;
        collector->current.server_id = new_server_id;
        if (sealed_current != NULL)
            *sealed_current = NULL;
        return AC_EV_OK;
    }
    if (status != AC_EV_OK)
        return status;
    collector->config.server_id = new_server_id;
    return AC_EV_OK;
}

AcEvStatus AcEv_Collector_AttestCompleted(AcEvCollector *collector,
                                        const uint8_t *key,
                                        size_t key_length)
{
    if (collector == NULL || key == NULL || key_length == 0)
        return AC_EV_INVALID_ARGUMENT;
    for (size_t index = 0; index < collector->completed_count; ++index) {
        AcEvStatus status = AcEv_Segment_Attest(&collector->completed[index],
                                                key, key_length);
        if (status != AC_EV_OK)
            return status;
    }
    return AC_EV_OK;
}

AcEvStatus AcEv_Collector_BuildManifest(AcEvCollector *collector,
                                       uint64_t bundle_id,
                                       uint32_t target_server_id,
                                       uint64_t transfer_id, uint64_t created_ns,
                                       uint32_t flags, const uint8_t *key,
                                       size_t key_length,
                                       AcEvManifest *manifest)
{
    AcEvStatus status;

    if (collector == NULL || manifest == NULL)
        return AC_EV_INVALID_ARGUMENT;
    status = AcEv_Manifest_Init(manifest, bundle_id,
                                collector->config.player_id,
                                collector->config.stream_id,
                                collector->config.server_id, target_server_id,
                                transfer_id, created_ns, flags);
    if (status != AC_EV_OK)
        return status;
    for (size_t index = 0; index < collector->completed_count; ++index) {
        status = AcEv_Manifest_AddSegment(manifest,
                                          &collector->completed[index]);
        if (status != AC_EV_OK) {
            AcEv_Manifest_Free(manifest);
            return status;
        }
    }
    return AcEv_Manifest_Seal(manifest, key, key_length);
}

AcEvStatus AcEv_Collector_ExportBundle(AcEvCollector *collector,
                                       uint64_t bundle_id,
                                       uint32_t target_server_id,
                                       uint64_t transfer_id, uint64_t created_ns,
                                       uint32_t flags, const uint8_t *key,
                                       size_t key_length, uint8_t **encoded,
                                       size_t *encoded_length)
{
    AcEvManifest manifest;
    AcEvStatus status;

    if (collector == NULL || encoded == NULL || encoded_length == NULL)
        return AC_EV_INVALID_ARGUMENT;
    status = AcEv_Collector_BuildManifest(
        collector, bundle_id, target_server_id, transfer_id, created_ns, flags,
        key, key_length, &manifest);
    if (status != AC_EV_OK)
        return status;
    status = AcEv_Bundle_Encode(&manifest, collector->completed,
                                collector->completed_count, encoded,
                                encoded_length);
    AcEv_Manifest_Free(&manifest);
    return status;
}

struct AcEvLedger {
    AcEvSegment *segments;
    size_t count;
    size_t capacity;
};

AcEvLedger *AcEv_Ledger_Create(void)
{
    AcEvLedger *ledger = (AcEvLedger *)calloc(1, sizeof(*ledger));
    return ledger;
}

void AcEv_Ledger_Destroy(AcEvLedger *ledger)
{
    if (ledger == NULL)
        return;
    for (size_t index = 0; index < ledger->count; ++index)
        AcEv_Segment_Free(&ledger->segments[index]);
    free(ledger->segments);
    free(ledger);
}

AcEvStatus AcEv_Ledger_AddSegment(AcEvLedger *ledger,
                                  const AcEvSegment *segment)
{
    AcEvSegment *grown;
    AcEvStatus status;

    if (ledger == NULL || segment == NULL)
        return AC_EV_INVALID_ARGUMENT;
    for (size_t index = 0; index < ledger->count; ++index) {
        if (ledger->segments[index].segment_index == segment->segment_index) {
            if (AcEv_ConstantTimeEqual(ledger->segments[index].segment_hash,
                                       segment->segment_hash))
                return AC_EV_OK;
            return AC_EV_CONFLICT;
        }
    }

    if (ledger->count == ledger->capacity) {
        size_t new_capacity = ledger->capacity ? ledger->capacity * 2 : 16;
        grown = (AcEvSegment *)realloc(ledger->segments,
                                        new_capacity * sizeof(*grown));
        if (grown == NULL)
            return AC_EV_NOMEM;
        ledger->segments = grown;
        ledger->capacity = new_capacity;
    }

    status = AcEv_Segment_Clone(segment, &ledger->segments[ledger->count]);
    if (status != AC_EV_OK)
        return status;
    ++ledger->count;
    return AC_EV_OK;
}

AcEvStatus AcEv_Ledger_AddSegmentBytes(AcEvLedger *ledger,
                                      const uint8_t *data, size_t length,
                                      const uint8_t *key, size_t key_length,
                                      int verify_receipt)
{
    AcEvSegment segment;
    AcEvStatus status;

    status = AcEv_Segment_Decode(data, length, &segment);
    if (status != AC_EV_OK)
        return status;
    if (verify_receipt) {
        status = AcEv_Segment_Verify(&segment, key, key_length, 1);
        if (status != AC_EV_OK) {
            AcEv_Segment_Free(&segment);
            return status;
        }
    }
    status = AcEv_Ledger_AddSegment(ledger, &segment);
    AcEv_Segment_Free(&segment);
    return status;
}

AcEvStatus AcEv_Ledger_AddBundleBytes(AcEvLedger *ledger,
                                     const uint8_t *data, size_t length,
                                     const uint8_t *segment_key,
                                     size_t segment_key_length,
                                     int verify_receipts)
{
    AcEvBundle bundle;
    AcEvStatus status = AcEv_Bundle_Decode(data, length, &bundle);
    size_t index;

    if (status != AC_EV_OK)
        return status;
    for (index = 0; index < bundle.segment_count; ++index) {
        if (verify_receipts) {
            status = AcEv_Segment_Verify(&bundle.segments[index], segment_key,
                                          segment_key_length, 1);
            if (status != AC_EV_OK)
                break;
        }
        status = AcEv_Ledger_AddSegment(ledger, &bundle.segments[index]);
        if (status != AC_EV_OK && status != AC_EV_DUPLICATE)
            break;
    }
    AcEv_Bundle_Free(&bundle);
    return status;
}

size_t AcEv_Ledger_SegmentCount(const AcEvLedger *ledger)
{
    return ledger == NULL ? 0 : ledger->count;
}

const AcEvSegment *AcEv_Ledger_FindSegmentByIndex(const AcEvLedger *ledger,
                                                  uint32_t segment_index)
{
    if (ledger == NULL)
        return NULL;
    for (size_t index = 0; index < ledger->count; ++index) {
        if (ledger->segments[index].segment_index == segment_index)
            return &ledger->segments[index];
    }
    return NULL;
}

const AcEvSegment *AcEv_Ledger_FindSegmentByHash(const AcEvLedger *ledger,
                                                 const AcEvHash hash)
{
    if (ledger == NULL || hash == NULL)
        return NULL;
    for (size_t index = 0; index < ledger->count; ++index) {
        if (AcEv_ConstantTimeEqual(ledger->segments[index].segment_hash, hash))
            return &ledger->segments[index];
    }
    return NULL;
}

AcEvStatus AcEv_Ledger_ExportSegment(const AcEvLedger *ledger,
                                    uint32_t segment_index, uint8_t **encoded,
                                    size_t *encoded_length)
{
    const AcEvSegment *segment = AcEv_Ledger_FindSegmentByIndex(
        ledger, segment_index);
    if (segment == NULL)
        return AC_EV_NOT_FOUND;
    return AcEv_Segment_Encode(segment, encoded, encoded_length);
}

static int ac_ev_compare_record_timeline(const void *left, const void *right)
{
    const AcEvRecord *left_record = *(const AcEvRecord *const *)left;
    const AcEvRecord *right_record = *(const AcEvRecord *const *)right;
    if (left_record->time_ns < right_record->time_ns)
        return -1;
    if (left_record->time_ns > right_record->time_ns)
        return 1;
    if (left_record->sequence < right_record->sequence)
        return -1;
    if (left_record->sequence > right_record->sequence)
        return 1;
    if (left_record->stream_id < right_record->stream_id)
        return -1;
    if (left_record->stream_id > right_record->stream_id)
        return 1;
    return 0;
}

AcEvStatus AcEv_Ledger_BuildTimeline(const AcEvLedger *ledger,
                                    AcEvRecord ***records, size_t *count)
{
    size_t total = 0;
    AcEvRecord **timeline;

    if (ledger == NULL || records == NULL || count == NULL)
        return AC_EV_INVALID_ARGUMENT;
    for (size_t segment_index = 0; segment_index < ledger->count;
         ++segment_index)
        total += ledger->segments[segment_index].record_count;
    timeline = (AcEvRecord **)malloc((total ? total : 1) * sizeof(*timeline));
    if (timeline == NULL)
        return AC_EV_NOMEM;

    size_t write_index = 0;
    for (size_t segment_index = 0; segment_index < ledger->count;
         ++segment_index) {
        const AcEvSegment *segment = &ledger->segments[segment_index];
        for (uint32_t record_index = 0; record_index < segment->record_count;
             ++record_index)
            timeline[write_index++] = &segment->records[record_index];
    }
    qsort(timeline, total, sizeof(*timeline), ac_ev_compare_record_timeline);
    *records = timeline;
    *count = total;
    return AC_EV_OK;
}

void AcEv_Ledger_FreeTimeline(AcEvRecord **records)
{
    free(records);
}

AcEvStatus AcEv_Ledger_Verify(const AcEvLedger *ledger,
                             const AcEvManifest *manifest,
                             const uint8_t *key, size_t key_length,
                             AcEvVerifyReport *report)
{
    const AcEvSegment **segments;
    AcEvStatus status;

    if (ledger == NULL || report == NULL)
        return AC_EV_INVALID_ARGUMENT;
    segments = (const AcEvSegment **)malloc(
        (ledger->count ? ledger->count : 1) * sizeof(*segments));
    if (segments == NULL)
        return AC_EV_NOMEM;
    for (size_t index = 0; index < ledger->count; ++index)
        segments[index] = &ledger->segments[index];
    status = ac_ev_verify_collection(segments, ledger->count, manifest, key,
                                     key_length, key, key_length, report);
    free(segments);
    return status;
}
