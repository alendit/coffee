#pragma once
#include "shot_store.h"

// Admission retains no queue borrow. The storage session owns SQLite
// handles across operations and releases them before its VFS lease.
#define COFFEE_SQL_STORAGE_BYTES 544U

// A dequeued shot has exactly one continuation after successful storage.
#define COFFEE_SQL_RECORD_ONLY 0U
#define COFFEE_SQL_PUBLISH_HISTORY 1U
#define COFFEE_SQL_RECOVER_LOSS 2U
#define COFFEE_SQL_SCHEDULE_FIT 3U

#define COFFEE_DB_ACQUIRE_HEAP 1U
#define COFFEE_DB_ATTACH 2U
#define COFFEE_DB_STAGE 3U
#define COFFEE_DB_ADMIT 4U
#define COFFEE_DB_RETURN 5U
#define COFFEE_DB_FAILED 11U
#define COFFEE_DB_CLOSE 12U
#define COFFEE_DB_INVALIDATE 13U
#define COFFEE_DB_FINALIZE 14U
#define COFFEE_DB_RELEASE_STAGE 15U
#define COFFEE_DB_DISCONNECT 16U
#define COFFEE_DB_STOP 17U
#define COFFEE_DB_HEAP 18U
#define COFFEE_DB_CONNECTION 19U
#define COFFEE_DB_SCRATCH 20U
#define COFFEE_DB_CLOSED 21U
#define COFFEE_DB_RETRY 22U
#define COFFEE_DB_RELEASE 23U

// Synchronous requests and the individual SQLite operations they can produce.
#define COFFEE_DB_BATCH 24U
#define COFFEE_DB_FLUSH 25U
#define COFFEE_DB_BEGIN 26U
#define COFFEE_DB_COMMIT 27U
#define COFFEE_DB_ABORT 28U
#define COFFEE_DB_ABORT_BATCH 29U
#define COFFEE_DB_ABORT_FINAL 30U
#define COFFEE_DB_REQUEST 31U
#define COFFEE_DB_OPEN_BATCH 32U
#define COFFEE_DB_OPEN_WRITE 33U
#define COFFEE_DB_COMMIT_BATCH 34U
#define COFFEE_DB_COMMIT_WRITE 35U
#define COFFEE_DB_UNDO 36U
#define COFFEE_DB_DONE 37U

#define COFFEE_SQL_DONE 0U
#define COFFEE_SQL_CLEAR 1U
#define COFFEE_SQL_ROLLBACK 2U
#define COFFEE_SQL_PURGE 3U
#define COFFEE_SQL_PURGE_IDLE 4U
#define COFFEE_SQL_DELETE_ORPHANS 5U
#define COFFEE_SQL_BEGIN 6U
#define COFFEE_SQL_SAMPLE 7U
#define COFFEE_SQL_CORRECTION 8U
#define COFFEE_SQL_SCALE 9U
#define COFFEE_SQL_PRESSURE 10U
#define COFFEE_SQL_FINALIZE 11U
#define COFFEE_SQL_THERMAL_PENDING 12U
#define COFFEE_SQL_THERMAL_DURABLE 13U
#define COFFEE_SQL_LATE_READ 14U
#define COFFEE_SQL_LATE_ABORT 15U
#define COFFEE_SQL_LATE_WRITE 16U

typedef struct {
    coffee_shot_start_t start;
    coffee_profile_trace_entry_t profile_trace[COFFEE_RECIPE_PROFILE_TRACE_ENTRIES];
    uint64_t last_sequence;
    uint64_t end_us;
    coffee_shot_scale_metrics_t scale_metrics;
    coffee_shot_preinfusion_t preinfusion;
    char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];
    uint32_t quality_flags;
    uint32_t scale_quality_flags;
    uint8_t status;
    uint8_t sequence_contiguous;
    uint8_t has_end;
    uint8_t profile_trace_count;
    uint8_t pending;
} coffee_staged_shot_t;

typedef struct {
    int64_t previous_sequence;
    uint64_t start_us;
    uint64_t end_us;
    uint64_t tail_end_us;
    uint32_t flags;
    int32_t code;
    uint8_t status;
    uint8_t has_end;
    uint8_t contiguous;
    uint8_t tail_reason;
    uint8_t cleared;
} coffee_sql_receipt_t;

#ifdef __cplusplus
extern "C" uint8_t coffee_storage_route(
    const coffee_shot_event_t *event, const coffee_shot_loss_t *loss);
extern "C" uint8_t coffee_admission_step(
    void *state, coffee_staged_shot_t *row, const coffee_shot_event_t *event,
    const coffee_shot_loss_t *loss, coffee_sql_receipt_t *receipt,
    const char **message);
#endif
