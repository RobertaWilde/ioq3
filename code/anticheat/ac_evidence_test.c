#define _POSIX_C_SOURCE 199309L

#include "ac_evidence.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failures;

#define CHECK(condition)                                                        \
    do {                                                                       \
        if (!(condition)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);        \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

#define TEST_KEY "cross-server-evidence-key"
#define TEST_KEY_LENGTH (sizeof(TEST_KEY) - 1)
#define TEST_STREAM_ID 0x41434556u
#define TEST_PLAYER_ID 0x12345678u

static uint64_t now_ns(void)
{
    struct timespec time_value;
    clock_gettime(CLOCK_MONOTONIC, &time_value);
    return (uint64_t)time_value.tv_sec * 1000000000ULL +
           (uint64_t)time_value.tv_nsec;
}

static int compare_uint64(const void *left, const void *right)
{
    uint64_t left_value = *(const uint64_t *)left;
    uint64_t right_value = *(const uint64_t *)right;
    if (left_value < right_value)
        return -1;
    if (left_value > right_value)
        return 1;
    return 0;
}

static void fill_payload(uint8_t *payload, size_t length, uint64_t seed)
{
    for (size_t index = 0; index < length; ++index)
        payload[index] = (uint8_t)(seed + (uint64_t)index * 37u +
                                   (index >> 3));
}

static void put_sequence_payload(uint8_t payload[64], uint64_t sequence)
{
    memset(payload, 0, 64);
    memcpy(payload, &sequence, sizeof(sequence));
    fill_payload(payload + 8, 56, sequence * 0x9e3779b97f4a7c15ULL);
}

static void expect_hex_hash(const AcEvHash hash, const char *expected_hex)
{
    char actual_hex[AC_EV_HASH_SIZE * 2 + 1];
    for (size_t index = 0; index < AC_EV_HASH_SIZE; ++index)
        snprintf(actual_hex + index * 2, 3, "%02x", hash[index]);
    CHECK(strcmp(actual_hex, expected_hex) == 0);
}

static void test_crypto_vectors(void)
{
    AcEvHash digest;
    AcEvHash mac;

    AcEv_Sha256((const uint8_t *)"", 0, digest);
    expect_hex_hash(digest,
                     "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    AcEv_Sha256((const uint8_t *)"abc", 3, digest);
    expect_hex_hash(digest,
                     "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    AcEv_HmacSha256((const uint8_t *)"key", 3,
                    (const uint8_t *)"The quick brown fox jumps over the lazy dog",
                    43, mac);
    expect_hex_hash(mac,
                    "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
}

static void test_record_roundtrip_and_tamper(void)
{
    AcEvRecord record;
    AcEvRecord decoded;
    uint8_t *encoded = NULL;
    size_t encoded_length = 0;

    memset(&record, 0, sizeof(record));
    record.stream_id = TEST_STREAM_ID;
    record.player_id = TEST_PLAYER_ID;
    record.server_id = 1001;
    record.frame_index = 17;
    record.sequence = 1001;
    record.time_ns = 123456789ULL;
    record.monotonic_ns = 987654321ULL;
    record.type = AC_EV_EVENT_INPUT;
    record.payload_length = 40;
    fill_payload(record.payload, record.payload_length, 77);

    CHECK(AcEv_Record_Finalize(&record) == AC_EV_OK);
    CHECK(AcEv_Record_Verify(&record) == AC_EV_OK);
    CHECK(AcEv_Record_Encode(&record, &encoded, &encoded_length) == AC_EV_OK);
    CHECK(encoded_length > 0);
    CHECK(AcEv_Record_Decode(encoded, encoded_length, &decoded) == AC_EV_OK);
    CHECK(decoded.sequence == record.sequence);
    CHECK(decoded.frame_index == record.frame_index);
    CHECK(decoded.payload_length == record.payload_length);
    CHECK(memcmp(decoded.payload, record.payload, record.payload_length) == 0);

    encoded[10] ^= 0x80;
    CHECK(AcEv_Record_Decode(encoded, encoded_length, &decoded) != AC_EV_OK);
    free(encoded);
}

static void test_cross_server_gap_repair(void)
{
    AcEvCollectorConfig config;
    AcEvCollector *collector;
    AcEvManifest manifest;
    AcEvBundle bundle;
    AcEvLedger *target;
    AcEvVerifyReport report;
    uint8_t *bundle_bytes = NULL;
    size_t bundle_length = 0;
    uint8_t *missing_bytes = NULL;
    size_t missing_length = 0;
    uint8_t *tampered_bytes;
    AcEvVerifyReport bad_report;
    uint8_t payload[64];

    memset(&config, 0, sizeof(config));
    config.stream_id = TEST_STREAM_ID;
    config.player_id = TEST_PLAYER_ID;
    config.server_id = 1001;
    config.segment_record_capacity = 4;
    collector = AcEv_Collector_Create(&config);
    CHECK(collector != NULL);

    for (uint64_t sequence = 1; sequence <= 8; ++sequence) {
        put_sequence_payload(payload, sequence);
        CHECK(AcEv_Collector_RecordFrame(
                  collector, (uint32_t)sequence, sequence * 50000000ULL,
                  sequence * 1000000ULL, AC_EV_EVENT_FRAME, payload,
                  sizeof(payload), NULL) == AC_EV_OK);
        if (sequence % 4 == 0)
            CHECK(AcEv_Collector_SealIfFull(collector, NULL) == AC_EV_OK);
    }
    CHECK(AcEv_Collector_RotateServer(collector, 1002, NULL) == AC_EV_OK);
    for (uint64_t sequence = 9; sequence <= 12; ++sequence) {
        put_sequence_payload(payload, sequence);
        CHECK(AcEv_Collector_RecordFrame(
                  collector, (uint32_t)sequence, sequence * 50000000ULL,
                  sequence * 1000000ULL, AC_EV_EVENT_FRAME, payload,
                  sizeof(payload), NULL) == AC_EV_OK);
        if (sequence % 4 == 0)
            CHECK(AcEv_Collector_SealIfFull(collector, NULL) == AC_EV_OK);
    }

    CHECK(AcEv_Collector_CompletedCount(collector) == 3);
    CHECK(AcEv_Collector_AttestCompleted(collector, (const uint8_t *)TEST_KEY,
                                        TEST_KEY_LENGTH) == AC_EV_OK);
    CHECK(AcEv_Collector_BuildManifest(
              collector, 9001, 1002, 777, 123456789ULL,
              AC_EV_SEGMENT_FLAG_CROSS_SERVER, (const uint8_t *)TEST_KEY,
              TEST_KEY_LENGTH, &manifest) == AC_EV_OK);
    manifest.source_server_id = 1001;
    manifest.target_server_id = 1002;
    CHECK(AcEv_Manifest_Seal(&manifest, (const uint8_t *)TEST_KEY,
                             TEST_KEY_LENGTH) == AC_EV_OK);
    CHECK(AcEv_Bundle_Encode(&manifest, AcEv_Collector_CompletedSegments(collector),
                             AcEv_Collector_CompletedCount(collector),
                             &bundle_bytes,
                             &bundle_length) == AC_EV_OK);
    AcEv_Manifest_Free(&manifest);

    CHECK(AcEv_Bundle_Decode(bundle_bytes, bundle_length, &bundle) == AC_EV_OK);
    memset(&report, 0, sizeof(report));
    CHECK(AcEv_Bundle_Verify(&bundle, (const uint8_t *)TEST_KEY,
                             TEST_KEY_LENGTH, (const uint8_t *)TEST_KEY,
                             TEST_KEY_LENGTH, &report) == AC_EV_OK);
    CHECK(report.segment_count == 3);
    CHECK(report.record_count == 12);
    CHECK(report.sequence_first == 1);
    CHECK(report.sequence_last == 12);
    CHECK(report.missing_sequence_range_count == 0);
    CHECK(report.missing_reference_count == 0);
    AcEv_VerifyReport_Free(&report);

    target = AcEv_Ledger_Create();
    CHECK(target != NULL);
    for (size_t index = 0; index < bundle.segment_count; ++index) {
        if (index == 1)
            continue;
        CHECK(AcEv_Segment_Encode(&bundle.segments[index], &missing_bytes,
                                  &missing_length) == AC_EV_OK);
        CHECK(AcEv_Ledger_AddSegmentBytes(target, missing_bytes, missing_length,
                                          (const uint8_t *)TEST_KEY,
                                          TEST_KEY_LENGTH, 1) == AC_EV_OK);
        free(missing_bytes);
        missing_bytes = NULL;
        missing_length = 0;
    }

    memset(&report, 0, sizeof(report));
    CHECK(AcEv_Ledger_Verify(target, &bundle.manifest,
                             (const uint8_t *)TEST_KEY, TEST_KEY_LENGTH,
                             &report) == AC_EV_GAP);
    CHECK(report.missing_reference_count == 1);
    CHECK(report.missing_references[0].segment_index == 1);
    CHECK(report.missing_sequence_range_count == 1);
    CHECK(report.missing_sequence_ranges[0].start == 5);
    CHECK(report.missing_sequence_ranges[0].end == 8);
    CHECK(report.missing_segment_range_count == 1);
    CHECK(report.missing_segment_ranges[0].start == 1);
    CHECK(report.missing_segment_ranges[0].end == 1);
    AcEv_VerifyReport_Free(&report);

    CHECK(AcEv_Segment_Encode(&bundle.segments[1], &missing_bytes,
                              &missing_length) == AC_EV_OK);
    CHECK(AcEv_Ledger_AddSegmentBytes(target, missing_bytes, missing_length,
                                      (const uint8_t *)TEST_KEY,
                                      TEST_KEY_LENGTH, 1) == AC_EV_OK);
    CHECK(AcEv_Ledger_AddSegmentBytes(target, missing_bytes, missing_length,
                                      (const uint8_t *)TEST_KEY,
                                      TEST_KEY_LENGTH, 1) == AC_EV_OK);
    free(missing_bytes);

    memset(&report, 0, sizeof(report));
    CHECK(AcEv_Ledger_Verify(target, &bundle.manifest,
                             (const uint8_t *)TEST_KEY, TEST_KEY_LENGTH,
                             &report) == AC_EV_OK);
    CHECK(report.timeline_complete);
    CHECK(report.missing_sequence_range_count == 0);
    CHECK(report.missing_segment_range_count == 0);
    AcEv_VerifyReport_Free(&report);

    bundle.segments[0].receipt[0] ^= 0xff;
    memset(&bad_report, 0, sizeof(bad_report));
    CHECK(AcEv_Bundle_Verify(&bundle, (const uint8_t *)TEST_KEY,
                             TEST_KEY_LENGTH, (const uint8_t *)TEST_KEY,
                             TEST_KEY_LENGTH, &bad_report) == AC_EV_TAMPERED);
    CHECK(!bad_report.segment_receipts_valid);
    AcEv_VerifyReport_Free(&bad_report);

    tampered_bytes = (uint8_t *)malloc(bundle_length);
    CHECK(tampered_bytes != NULL);
    memcpy(tampered_bytes, bundle_bytes, bundle_length);
    tampered_bytes[300] ^= 0x01;
    AcEvBundle tampered_bundle;
    CHECK(AcEv_Bundle_Decode(tampered_bytes, bundle_length,
                             &tampered_bundle) != AC_EV_OK);
    free(tampered_bytes);

    AcEv_Bundle_Free(&bundle);
    free(bundle_bytes);
    AcEv_Ledger_Destroy(target);
    AcEv_Collector_Destroy(collector);
}

static void test_interrupted_collection_backfill(void)
{
    AcEvLedger *ledger = AcEv_Ledger_Create();
    AcEvManifest manifest;
    AcEvSegment before;
    AcEvSegment after;
    AcEvSegment backfill;
    AcEvHash before_hash;
    AcEvVerifyReport report;
    AcEvRecord **timeline = NULL;
    size_t timeline_count = 0;

    CHECK(ledger != NULL);
    CHECK(AcEv_Manifest_Init(&manifest, 5001, TEST_PLAYER_ID, TEST_STREAM_ID,
                              1001, 1002, 888, 424242ULL, 0) == AC_EV_OK);

    CHECK(AcEv_Segment_Init(&before, TEST_STREAM_ID, TEST_PLAYER_ID, 1001, 0,
                            NULL, 8) == AC_EV_OK);
    for (uint64_t sequence = 1; sequence <= 4; ++sequence) {
        AcEvRecord record;
        memset(&record, 0, sizeof(record));
        record.stream_id = TEST_STREAM_ID;
        record.player_id = TEST_PLAYER_ID;
        record.server_id = 1001;
        record.sequence = sequence;
        record.time_ns = sequence * 1000000ULL;
        record.type = AC_EV_EVENT_FRAME;
        put_sequence_payload(record.payload, sequence);
        record.payload_length = 64;
        CHECK(AcEv_Segment_AddRecord(&before, &record) == AC_EV_OK);
    }
    CHECK(AcEv_Segment_Seal(&before) == AC_EV_OK);
    CHECK(AcEv_Segment_Attest(&before, (const uint8_t *)TEST_KEY,
                              TEST_KEY_LENGTH) == AC_EV_OK);
    memcpy(before_hash, before.segment_hash, AC_EV_HASH_SIZE);
    CHECK(AcEv_Manifest_AddSegment(&manifest, &before) == AC_EV_OK);
    CHECK(AcEv_Ledger_AddSegment(ledger, &before) == AC_EV_OK);
    AcEv_Segment_Free(&before);

    CHECK(AcEv_Segment_Init(&after, TEST_STREAM_ID, TEST_PLAYER_ID, 1001, 1,
                            before_hash, 8) == AC_EV_OK);
    for (uint64_t sequence = 9; sequence <= 12; ++sequence) {
        AcEvRecord record;
        memset(&record, 0, sizeof(record));
        record.stream_id = TEST_STREAM_ID;
        record.player_id = TEST_PLAYER_ID;
        record.server_id = 1001;
        record.sequence = sequence;
        record.time_ns = sequence * 1000000ULL;
        record.type = AC_EV_EVENT_FRAME;
        put_sequence_payload(record.payload, sequence);
        record.payload_length = 64;
        CHECK(AcEv_Segment_AddRecord(&after, &record) == AC_EV_OK);
    }
    CHECK(AcEv_Segment_Seal(&after) == AC_EV_OK);
    CHECK(AcEv_Segment_Attest(&after, (const uint8_t *)TEST_KEY,
                              TEST_KEY_LENGTH) == AC_EV_OK);
    CHECK(AcEv_Manifest_AddSegment(&manifest, &after) == AC_EV_OK);
    CHECK(AcEv_Ledger_AddSegment(ledger, &after) == AC_EV_OK);
    AcEv_Segment_Free(&after);

    CHECK(AcEv_Segment_Init(&backfill, TEST_STREAM_ID, TEST_PLAYER_ID, 1001, 7,
                            before_hash, 8) == AC_EV_OK);
    backfill.flags |= AC_EV_SEGMENT_FLAG_BACKFILL;
    for (uint64_t sequence = 5; sequence <= 8; ++sequence) {
        AcEvRecord record;
        memset(&record, 0, sizeof(record));
        record.stream_id = TEST_STREAM_ID;
        record.player_id = TEST_PLAYER_ID;
        record.server_id = 1001;
        record.sequence = sequence;
        record.time_ns = sequence * 1000000ULL;
        record.type = AC_EV_EVENT_BACKFILL;
        put_sequence_payload(record.payload, sequence);
        record.payload_length = 64;
        CHECK(AcEv_Segment_AddRecord(&backfill, &record) == AC_EV_OK);
    }
    CHECK(AcEv_Segment_Seal(&backfill) == AC_EV_OK);
    CHECK(AcEv_Segment_Attest(&backfill, (const uint8_t *)TEST_KEY,
                              TEST_KEY_LENGTH) == AC_EV_OK);
    CHECK(AcEv_Manifest_AddSegment(&manifest, &backfill) == AC_EV_OK);
    CHECK(AcEv_Ledger_AddSegment(ledger, &backfill) == AC_EV_OK);
    AcEv_Segment_Free(&backfill);

    CHECK(AcEv_Manifest_Seal(&manifest, (const uint8_t *)TEST_KEY,
                           TEST_KEY_LENGTH) == AC_EV_OK);
    memset(&report, 0, sizeof(report));
    CHECK(AcEv_Ledger_Verify(ledger, &manifest, (const uint8_t *)TEST_KEY,
                             TEST_KEY_LENGTH, &report) == AC_EV_OK);
    CHECK(report.record_count == 12);
    CHECK(report.missing_sequence_range_count == 0);
    AcEv_VerifyReport_Free(&report);

    CHECK(AcEv_Ledger_BuildTimeline(ledger, &timeline, &timeline_count) ==
          AC_EV_OK);
    CHECK(timeline_count == 12);
    for (size_t index = 0; index < timeline_count; ++index)
        CHECK(timeline[index]->sequence == (uint64_t)index + 1);
    AcEv_Ledger_FreeTimeline(timeline);
    AcEv_Manifest_Free(&manifest);
    AcEv_Ledger_Destroy(ledger);
}

static int test_four_hour_continuity(uint64_t frame_count,
                                     uint32_t segment_capacity)
{
    AcEvCollectorConfig config;
    AcEvCollector *collector;
    AcEvBundle bundle;
    AcEvVerifyReport report;
    uint8_t *bundle_bytes = NULL;
    size_t bundle_length = 0;
    uint8_t payload[64];
    uint64_t started = now_ns();
    int result = 0;

    memset(&config, 0, sizeof(config));
    config.stream_id = TEST_STREAM_ID;
    config.player_id = TEST_PLAYER_ID;
    config.server_id = 1001;
    config.segment_record_capacity = segment_capacity;
    collector = AcEv_Collector_Create(&config);
    if (collector == NULL)
        return 1;

    for (uint64_t index = 0; index < frame_count; ++index) {
        put_sequence_payload(payload, index + 1);
        if (AcEv_Collector_RecordFrame(
                collector, (uint32_t)(index + 1),
                (index + 1) * 50000000ULL, (index + 1) * 1000000ULL,
                AC_EV_EVENT_FRAME, payload, sizeof(payload),
                NULL) != AC_EV_OK) {
            printf("FAIL: record frame %llu\n", (unsigned long long)index);
            result = 1;
            break;
        }
        if ((index + 1) % segment_capacity == 0 &&
            AcEv_Collector_SealCurrent(collector, NULL) != AC_EV_OK) {
            printf("FAIL: seal frame %llu\n", (unsigned long long)index);
            result = 1;
            break;
        }
    }

    if (result == 0) {
        if (AcEv_Collector_AttestCompleted(
                collector, (const uint8_t *)TEST_KEY,
                TEST_KEY_LENGTH) != AC_EV_OK ||
            AcEv_Collector_ExportBundle(
                collector, 4000001, 1002, 4004, 1797000000ULL,
                AC_EV_SEGMENT_FLAG_CROSS_SERVER, (const uint8_t *)TEST_KEY,
                TEST_KEY_LENGTH, &bundle_bytes, &bundle_length) != AC_EV_OK ||
            AcEv_Bundle_Decode(bundle_bytes, bundle_length, &bundle) !=
                AC_EV_OK ||
            AcEv_Bundle_Verify(&bundle, (const uint8_t *)TEST_KEY,
                               TEST_KEY_LENGTH, (const uint8_t *)TEST_KEY,
                               TEST_KEY_LENGTH, &report) != AC_EV_OK) {
            printf("FAIL: four-hour bundle verification\n");
            result = 1;
        } else {
            int complete = report.record_count == frame_count &&
                            report.segment_count ==
                                frame_count / segment_capacity &&
                            report.sequence_first == 1 &&
                            report.sequence_last == frame_count &&
                            report.missing_sequence_range_count == 0 &&
                            report.missing_segment_range_count == 0 &&
                            report.missing_reference_count == 0;
            printf("four-hour simulation: frames=%llu segments=%zu "
                   "records=%zu elapsed_ms=%.2f complete=%s\n",
                   (unsigned long long)frame_count, report.segment_count,
                   report.record_count,
                   (double)(now_ns() - started) / 1000000.0,
                   complete ? "yes" : "no");
            if (!complete) {
                printf("FAIL: completeness report seq ranges=%zu segment "
                       "ranges=%zu refs=%zu\n",
                       report.missing_sequence_range_count,
                       report.missing_segment_range_count,
                       report.missing_reference_count);
                result = 1;
            }
            AcEv_VerifyReport_Free(&report);
            AcEv_Bundle_Free(&bundle);
        }
    }

    free(bundle_bytes);
    AcEv_Collector_Destroy(collector);
    return result;
}

static int run_benchmark(size_t iterations, uint32_t payload_length,
                         int enforce_budget)
{
    AcEvCollectorConfig config;
    AcEvCollector *collector;
    uint64_t *samples;
    uint8_t payload[AC_EV_MAX_PAYLOAD_SIZE];
    uint64_t total_start;
    uint64_t total_end;
    uint64_t sum = 0;
    uint64_t maximum = 0;
    size_t p99_index;
    size_t p999_index;
    uint64_t p50;
    uint64_t p99;
    uint64_t p999;
    int failed = 0;

    if (payload_length > AC_EV_MAX_PAYLOAD_SIZE)
        payload_length = AC_EV_MAX_PAYLOAD_SIZE;
    memset(&config, 0, sizeof(config));
    config.stream_id = TEST_STREAM_ID;
    config.player_id = TEST_PLAYER_ID;
    config.server_id = 1001;
    config.segment_record_capacity = 1024;
    collector = AcEv_Collector_Create(&config);
    samples = (uint64_t *)malloc(iterations * sizeof(*samples));
    if (collector == NULL || samples == NULL) {
        free(samples);
        AcEv_Collector_Destroy(collector);
        return 1;
    }
    fill_payload(payload, payload_length, 12345);

    total_start = now_ns();
    for (size_t index = 0; index < iterations; ++index) {
        uint64_t start = now_ns();
        AcEvStatus status = AcEv_Collector_RecordFrame(
            collector, (uint32_t)index, index * 1000000ULL,
            index * 1000ULL, AC_EV_EVENT_FRAME, payload, payload_length,
            NULL);
        uint64_t end = now_ns();
        if (status != AC_EV_OK) {
            printf("FAIL: benchmark record %zu status=%s\n", index,
                   AcEv_StatusName(status));
            failed = 1;
            break;
        }
        samples[index] = end - start;
        sum += samples[index];
        if (samples[index] > maximum)
            maximum = samples[index];
        if ((index + 1) % 1024 == 0) {
            if (AcEv_Collector_SealCurrent(collector, NULL) != AC_EV_OK) {
                printf("FAIL: benchmark seal at %zu\n", index);
                failed = 1;
                break;
            }
        }
    }
    total_end = now_ns();

    if (!failed) {
        qsort(samples, iterations, sizeof(*samples), compare_uint64);
        p50 = samples[iterations / 2];
        p99_index = (size_t)((99ULL * iterations + 99ULL) / 100ULL);
        if (p99_index > iterations)
            p99_index = iterations;
        if (p99_index > 0)
            --p99_index;
        p99 = samples[p99_index];
        p999_index = (size_t)((999ULL * iterations + 999ULL) / 1000ULL);
        if (p999_index > iterations)
            p999_index = iterations;
        if (p999_index > 0)
            --p999_index;
        p999 = samples[p999_index];
        printf("benchmark: iterations=%zu payload=%uB total_ms=%.3f "
               "mean_ns=%.1f p50_ns=%llu p99_ns=%llu p999_ns=%llu "
               "max_ns=%llu budget_ns=300000\n",
               iterations, payload_length,
               (double)(total_end - total_start) / 1000000.0,
               (double)sum / (double)iterations,
               (unsigned long long)p50, (unsigned long long)p99,
               (unsigned long long)p999, (unsigned long long)maximum);
        if (enforce_budget &&
            (p99 > 300000ULL || p999 > 300000ULL)) {
            printf("FAIL: per-frame collection exceeds 0.3 ms budget\n");
            failed = 1;
        }
    }

    free(samples);
    AcEv_Collector_Destroy(collector);
    return failed;
}

static int run_frame_budget(size_t iterations, uint32_t segment_capacity,
                            int enforce_budget)
{
    AcEvCollectorConfig config;
    AcEvCollector *collector;
    uint64_t *samples;
    uint8_t payload[64];
    uint64_t sum = 0;
    uint64_t maximum = 0;
    uint64_t p50;
    uint64_t p99;
    uint64_t p999;
    uint64_t p9999;
    int failed = 0;

    if (segment_capacity == 0)
        segment_capacity = AC_EV_DEFAULT_SEGMENT_RECORDS;
    memset(&config, 0, sizeof(config));
    config.stream_id = TEST_STREAM_ID;
    config.player_id = TEST_PLAYER_ID;
    config.server_id = 1001;
    config.segment_record_capacity = segment_capacity;
    collector = AcEv_Collector_Create(&config);
    samples = (uint64_t *)malloc(iterations * sizeof(*samples));
    if (collector == NULL || samples == NULL) {
        free(samples);
        AcEv_Collector_Destroy(collector);
        return 1;
    }
    fill_payload(payload, sizeof(payload), 20261212ULL);

    for (size_t index = 0; index < iterations; ++index) {
        uint64_t start = now_ns();
        AcEvStatus record_status = AcEv_Collector_RecordFrame(
            collector, (uint32_t)index, (index + 1) * 50000000ULL,
            (index + 1) * 1000000ULL, AC_EV_EVENT_FRAME, payload,
            sizeof(payload), NULL);
        AcEvStatus seal_status = AcEv_Collector_SealIfFull(collector, NULL);
        uint64_t end = now_ns();
        if (record_status != AC_EV_OK || seal_status != AC_EV_OK) {
            printf("FAIL: frame budget at %zu record=%s seal=%s\n", index,
                   AcEv_StatusName(record_status),
                   AcEv_StatusName(seal_status));
            failed = 1;
            break;
        }
        samples[index] = end - start;
        sum += samples[index];
        if (samples[index] > maximum)
            maximum = samples[index];
    }

    if (!failed) {
        qsort(samples, iterations, sizeof(*samples), compare_uint64);
        p50 = samples[iterations / 2];
        p99 = samples[((99ULL * iterations + 99ULL) / 100ULL) - 1];
        p999 = samples[((999ULL * iterations + 999ULL) / 1000ULL) - 1];
        p9999 = samples[((9999ULL * iterations + 9999ULL) / 10000ULL) - 1];
        printf("frame-budget: iterations=%zu segment_capacity=%u "
               "completed_segments=%zu mean_ns=%.1f p50_ns=%llu "
               "p99_ns=%llu p999_ns=%llu p9999_ns=%llu max_ns=%llu "
               "budget_ns=300000\n",
               iterations, segment_capacity,
               AcEv_Collector_CompletedCount(collector),
               (double)sum / (double)iterations,
               (unsigned long long)p50, (unsigned long long)p99,
               (unsigned long long)p999, (unsigned long long)p9999,
               (unsigned long long)maximum);
        if (enforce_budget &&
            (p99 > 300000ULL || p999 > 300000ULL ||
             p9999 > 300000ULL)) {
            printf("FAIL: framed collection exceeds 0.3 ms budget\n");
            failed = 1;
        }
    }

    free(samples);
    AcEv_Collector_Destroy(collector);
    return failed;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--bench") == 0) {
        size_t iterations = argc >= 3 ? strtoull(argv[2], NULL, 10) : 1000000;
        uint32_t payload_length = argc >= 4 ? (uint32_t)atoi(argv[3]) : 64;
        return run_benchmark(iterations, payload_length, 0);
    }
    if (argc >= 2 && strcmp(argv[1], "--bench-check") == 0) {
        size_t iterations = argc >= 3 ? strtoull(argv[2], NULL, 10) : 1000000;
        uint32_t payload_length = argc >= 4 ? (uint32_t)atoi(argv[3]) : 64;
        return run_benchmark(iterations, payload_length, 1);
    }
    if ((argc >= 2 && strcmp(argv[1], "--frame-budget") == 0) ||
        (argc >= 2 && strcmp(argv[1], "--frame-check") == 0)) {
        size_t iterations = argc >= 3 ? strtoull(argv[2], NULL, 10) : 1000000;
        uint32_t capacity = argc >= 4 ? (uint32_t)atoi(argv[3]) : 128;
        return run_frame_budget(
            iterations, capacity,
            strcmp(argv[1], "--frame-check") == 0);
    }
    if (argc >= 2 && strcmp(argv[1], "--endurance") == 0) {
        uint64_t frames = argc >= 3 ? strtoull(argv[2], NULL, 10) : 864000;
        uint32_t capacity = argc >= 4 ? (uint32_t)atoi(argv[3]) : 64;
        return test_four_hour_continuity(frames, capacity);
    }

    test_crypto_vectors();
    test_record_roundtrip_and_tamper();
    test_cross_server_gap_repair();
    test_interrupted_collection_backfill();
    if (test_four_hour_continuity(288000, 64) != 0)
        ++g_failures;
    if (run_benchmark(100000, 64, 0) != 0)
        ++g_failures;

    if (g_failures != 0) {
        printf("ac_evidence tests: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("ac_evidence tests: all checks passed\n");
    return 0;
}
