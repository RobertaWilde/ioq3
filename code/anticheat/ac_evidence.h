#ifndef AC_EVIDENCE_H
#define AC_EVIDENCE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AC_EV_HASH_SIZE 32u
#define AC_EV_RECORD_MAGIC "ACRD"
#define AC_EV_SEGMENT_MAGIC "ACSG"
#define AC_EV_BUNDLE_MAGIC "ACEB"
#define AC_EV_FORMAT_VERSION 1u
#define AC_EV_MAX_PAYLOAD_SIZE 256u
#define AC_EV_DEFAULT_SEGMENT_RECORDS 128u

typedef uint8_t AcEvHash[AC_EV_HASH_SIZE];

typedef enum AcEvStatus {
    AC_EV_OK = 0,
    AC_EV_INVALID_ARGUMENT,
    AC_EV_NOMEM,
    AC_EV_TOO_LARGE,
    AC_EV_BUSY,
    AC_EV_DUPLICATE,
    AC_EV_CONFLICT,
    AC_EV_NOT_FOUND,
    AC_EV_TAMPERED,
    AC_EV_GAP,
    AC_EV_UNSUPPORTED
} AcEvStatus;

typedef enum AcEvEventType {
    AC_EV_EVENT_FRAME = 1,
    AC_EV_EVENT_INPUT = 2,
    AC_EV_EVENT_DETECTION = 3,
    AC_EV_EVENT_TRANSFER = 4,
    AC_EV_EVENT_BACKFILL = 5,
    AC_EV_EVENT_ANCHOR = 6
} AcEvEventType;

typedef enum AcEvSegmentFlag {
    AC_EV_SEGMENT_FLAG_BACKFILL = 1u << 0,
    AC_EV_SEGMENT_FLAG_CROSS_SERVER = 1u << 1
} AcEvSegmentFlag;

typedef struct AcEvRecord {
    uint64_t stream_id;
    uint64_t player_id;
    uint32_t server_id;
    uint32_t frame_index;
    uint64_t sequence;
    uint64_t time_ns;
    uint64_t monotonic_ns;
    uint16_t type;
    uint16_t flags;
    uint32_t payload_length;
    uint8_t payload[AC_EV_MAX_PAYLOAD_SIZE];
    AcEvHash record_hash;
} AcEvRecord;

typedef struct AcEvSegment {
    uint32_t version;
    uint64_t stream_id;
    uint64_t player_id;
    uint32_t server_id;
    uint32_t segment_index;
    uint32_t flags;
    uint32_t record_count;
    uint64_t sequence_start;
    uint64_t sequence_end;
    uint64_t time_start_ns;
    uint64_t time_end_ns;
    AcEvHash previous_segment_hash;
    AcEvHash chain_root;
    AcEvHash segment_hash;
    AcEvHash receipt;
    AcEvRecord *records;
    size_t record_capacity;
} AcEvSegment;

typedef struct AcEvSegmentRef {
    uint32_t server_id;
    uint32_t segment_index;
    uint32_t flags;
    uint32_t record_count;
    uint64_t sequence_start;
    uint64_t sequence_end;
    uint64_t time_start_ns;
    uint64_t time_end_ns;
    AcEvHash segment_hash;
    AcEvHash receipt;
} AcEvSegmentRef;

typedef struct AcEvManifest {
    uint32_t version;
    uint64_t bundle_id;
    uint64_t player_id;
    uint64_t stream_id;
    uint32_t source_server_id;
    uint32_t target_server_id;
    uint64_t transfer_id;
    uint64_t created_ns;
    uint32_t flags;
    size_t reference_count;
    AcEvSegmentRef *references;
    AcEvHash manifest_hash;
    AcEvHash manifest_receipt;
} AcEvManifest;

typedef struct AcEvBundle {
    AcEvManifest manifest;
    size_t segment_count;
    AcEvSegment *segments;
} AcEvBundle;

typedef struct AcEvSequenceRange {
    uint64_t start;
    uint64_t end;
} AcEvSequenceRange;

typedef struct AcEvVerifyReport {
    int records_valid;
    int segment_hashes_valid;
    int chain_roots_valid;
    int segment_receipts_valid;
    int manifest_valid;
    int timeline_complete;
    int no_duplicate_sequences;
    size_t segment_count;
    size_t record_count;
    uint64_t sequence_first;
    uint64_t sequence_last;
    uint64_t time_first_ns;
    uint64_t time_last_ns;
    size_t missing_sequence_range_count;
    AcEvSequenceRange *missing_sequence_ranges;
    size_t missing_segment_range_count;
    AcEvSequenceRange *missing_segment_ranges;
    size_t missing_reference_count;
    AcEvSegmentRef *missing_references;
} AcEvVerifyReport;

typedef struct AcEvCollectorConfig {
    uint64_t stream_id;
    uint64_t player_id;
    uint32_t server_id;
    uint32_t segment_record_capacity;
} AcEvCollectorConfig;

typedef struct AcEvCollector AcEvCollector;
typedef struct AcEvLedger AcEvLedger;

const char *AcEv_StatusName(AcEvStatus status);

void AcEv_Sha256(const uint8_t *data, size_t length, AcEvHash digest);
void AcEv_HmacSha256(const uint8_t *key, size_t key_length,
                     const uint8_t *data, size_t length, AcEvHash mac);
int AcEv_ConstantTimeEqual(const AcEvHash left, const AcEvHash right);

AcEvStatus AcEv_Record_Finalize(AcEvRecord *record);
AcEvStatus AcEv_Record_Verify(const AcEvRecord *record);
AcEvStatus AcEv_Record_Encode(const AcEvRecord *record, uint8_t **encoded,
                            size_t *encoded_length);
AcEvStatus AcEv_Record_Decode(const uint8_t *data, size_t length,
                            AcEvRecord *record);
void AcEv_Record_Free(AcEvRecord *record);

AcEvStatus AcEv_Segment_Init(AcEvSegment *segment, uint64_t stream_id,
                            uint64_t player_id, uint32_t server_id,
                            uint32_t segment_index,
                            const AcEvHash previous_segment_hash,
                            uint32_t record_capacity);
AcEvStatus AcEv_Segment_AddRecord(AcEvSegment *segment,
                                 const AcEvRecord *record);
AcEvStatus AcEv_Segment_Seal(AcEvSegment *segment);
AcEvStatus AcEv_Segment_Attest(AcEvSegment *segment, const uint8_t *key,
                             size_t key_length);
AcEvStatus AcEv_Segment_Verify(const AcEvSegment *segment, const uint8_t *key,
                              size_t key_length, int verify_receipt);
AcEvStatus AcEv_Segment_Clone(const AcEvSegment *source, AcEvSegment *target);
AcEvStatus AcEv_Segment_Encode(const AcEvSegment *segment, uint8_t **encoded,
                              size_t *encoded_length);
AcEvStatus AcEv_Segment_Decode(const uint8_t *data, size_t length,
                              AcEvSegment *segment);
void AcEv_Segment_Free(AcEvSegment *segment);

AcEvStatus AcEv_Manifest_Init(AcEvManifest *manifest, uint64_t bundle_id,
                              uint64_t player_id, uint64_t stream_id,
                              uint32_t source_server_id,
                              uint32_t target_server_id, uint64_t transfer_id,
                              uint64_t created_ns, uint32_t flags);
AcEvStatus AcEv_Manifest_AddSegment(AcEvManifest *manifest,
                                   const AcEvSegment *segment);
AcEvStatus AcEv_Manifest_Seal(AcEvManifest *manifest, const uint8_t *key,
                               size_t key_length);
AcEvStatus AcEv_Manifest_Verify(const AcEvManifest *manifest,
                               const uint8_t *key, size_t key_length);
AcEvStatus AcEv_Manifest_Encode(const AcEvManifest *manifest, uint8_t **encoded,
                              size_t *encoded_length);
AcEvStatus AcEv_Manifest_Decode(const uint8_t *data, size_t length,
                                AcEvManifest *manifest);
void AcEv_Manifest_Free(AcEvManifest *manifest);

AcEvStatus AcEv_Bundle_Encode(const AcEvManifest *manifest,
                             const AcEvSegment *segments, size_t segment_count,
                             uint8_t **encoded, size_t *encoded_length);
AcEvStatus AcEv_Bundle_Decode(const uint8_t *data, size_t length,
                              AcEvBundle *bundle);
void AcEv_Bundle_Free(AcEvBundle *bundle);
AcEvStatus AcEv_Bundle_Verify(const AcEvBundle *bundle,
                             const uint8_t *segment_key,
                             size_t segment_key_length,
                             const uint8_t *manifest_key,
                             size_t manifest_key_length,
                             AcEvVerifyReport *report);

AcEvCollector *AcEv_Collector_Create(const AcEvCollectorConfig *config);
void AcEv_Collector_Destroy(AcEvCollector *collector);
uint64_t AcEv_Collector_NextSequence(const AcEvCollector *collector);
size_t AcEv_Collector_CompletedCount(const AcEvCollector *collector);
const AcEvSegment *AcEv_Collector_CompletedSegment(const AcEvCollector *collector,
                                                   size_t index);
const AcEvSegment *AcEv_Collector_CompletedSegments(
    const AcEvCollector *collector);
AcEvStatus AcEv_Collector_RecordFrame(AcEvCollector *collector,
                                     uint32_t frame_index, uint64_t time_ns,
                                     uint64_t monotonic_ns, uint16_t type,
                                     const void *payload,
                                     uint32_t payload_length,
                                     AcEvRecord *output_record);
AcEvStatus AcEv_Collector_SealCurrent(AcEvCollector *collector,
                                     AcEvSegment **sealed_segment);
AcEvStatus AcEv_Collector_SealIfFull(AcEvCollector *collector,
                                     AcEvSegment **sealed_segment);
AcEvStatus AcEv_Collector_RotateServer(AcEvCollector *collector,
                                      uint32_t new_server_id,
                                      AcEvSegment **sealed_current);
AcEvStatus AcEv_Collector_AttestCompleted(AcEvCollector *collector,
                                          const uint8_t *key,
                                          size_t key_length);
AcEvStatus AcEv_Collector_BuildManifest(AcEvCollector *collector,
                                       uint64_t bundle_id,
                                       uint32_t target_server_id,
                                       uint64_t transfer_id, uint64_t created_ns,
                                       uint32_t flags, const uint8_t *key,
                                       size_t key_length,
                                       AcEvManifest *manifest);
AcEvStatus AcEv_Collector_ExportBundle(AcEvCollector *collector,
                                       uint64_t bundle_id,
                                       uint32_t target_server_id,
                                       uint64_t transfer_id, uint64_t created_ns,
                                       uint32_t flags, const uint8_t *key,
                                       size_t key_length, uint8_t **encoded,
                                       size_t *encoded_length);

AcEvLedger *AcEv_Ledger_Create(void);
void AcEv_Ledger_Destroy(AcEvLedger *ledger);
AcEvStatus AcEv_Ledger_AddSegment(AcEvLedger *ledger,
                                  const AcEvSegment *segment);
AcEvStatus AcEv_Ledger_AddSegmentBytes(AcEvLedger *ledger,
                                      const uint8_t *data, size_t length,
                                      const uint8_t *key, size_t key_length,
                                      int verify_receipt);
AcEvStatus AcEv_Ledger_AddBundleBytes(AcEvLedger *ledger,
                                     const uint8_t *data, size_t length,
                                     const uint8_t *segment_key,
                                     size_t segment_key_length,
                                     int verify_receipts);
size_t AcEv_Ledger_SegmentCount(const AcEvLedger *ledger);
const AcEvSegment *AcEv_Ledger_FindSegmentByIndex(const AcEvLedger *ledger,
                                                  uint32_t segment_index);
const AcEvSegment *AcEv_Ledger_FindSegmentByHash(const AcEvLedger *ledger,
                                                 const AcEvHash hash);
AcEvStatus AcEv_Ledger_ExportSegment(const AcEvLedger *ledger,
                                    uint32_t segment_index, uint8_t **encoded,
                                    size_t *encoded_length);
AcEvStatus AcEv_Ledger_BuildTimeline(const AcEvLedger *ledger,
                                    AcEvRecord ***records, size_t *count);
void AcEv_Ledger_FreeTimeline(AcEvRecord **records);
AcEvStatus AcEv_Ledger_Verify(const AcEvLedger *ledger,
                             const AcEvManifest *manifest,
                             const uint8_t *key, size_t key_length,
                             AcEvVerifyReport *report);

void AcEv_VerifyReport_Free(AcEvVerifyReport *report);

#ifdef __cplusplus
}
#endif

#endif
