#include "coffee_text.h"
#include "shot_store.h"
#include "pump_flow_debug.h"
#include "temperature_learning.h"

#include "coffee_sqlite_vfs.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <new>
#include <stdlib.h>
#if defined(COFFEE_SHOT_STORE_TESTING)
#include <time.h>
#endif

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

namespace {

constexpr int kApplicationId = 1129270854;  // ASCII "COFF".
constexpr int kSchemaVersion = 24;
#ifndef COFFEE_SHOT_SQLITE_HEAP_BYTES
#define COFFEE_SHOT_SQLITE_HEAP_BYTES (2U * 1024U * 1024U)
#endif
constexpr size_t kSqliteHeapBytes = COFFEE_SHOT_SQLITE_HEAP_BYTES;
constexpr int kSqliteLookasideSlotBytes = 128;
constexpr int kSqliteLookasideSlots = 32;
constexpr uint32_t kMaximumOffset = 100000;
// Bound the database to 256 MiB while retaining shot history.
constexpr uint32_t kMaximumPageCount = 65536;
constexpr const char kUnspecifiedId[] = "unspecified";
constexpr size_t kAdmissionTombstoneCount = 16;

enum : uint8_t {
    kAdmissionIdle = 0,
    kAdmissionPending = 1,
    kAdmissionFinalizing = 2,
};
enum : unsigned {
    kTestInsertSample = 1U,
    kTestInsertScale = 2U,
    kTestInsertPressure = 3U,
    kTestInsertThermal = 4U,
};

struct ShotAdmissionState {
    char dropped_ids[kAdmissionTombstoneCount][COFFEE_SHOT_ID_BYTES];
    coffee_shot_start_t start;
    coffee_profile_trace_entry_t profile_trace[COFFEE_RECIPE_PROFILE_TRACE_ENTRIES];
    sqlite3_stmt *sample_insert;
    sqlite3_stmt *thermal_insert_pending;
    sqlite3_stmt *thermal_insert_durable;
    sqlite3_stmt *thermal_owner_check;
    sqlite3_stmt *thermal_orphan_check;
    sqlite3_stmt *thermal_orphan_delete;
    sqlite3_stmt *scale_insert;
    sqlite3_stmt *pressure_insert;
    sqlite3_stmt *durable_sequence;
    sqlite3_stmt *durable_pressure_sequence_update;
    sqlite3_stmt *heat_insert;
    sqlite3_stmt *heat_read;
    sqlite3_stmt *heat_invalidate;
    sqlite3_stmt *shot_insert;
    sqlite3_stmt *samples_copy;
    sqlite3_stmt *thermal_samples_copy;
    sqlite3_stmt *late_samples_copy;
    sqlite3_stmt *pressure_aggregate;
    sqlite3_stmt *scale_aggregate;
    sqlite3_stmt *tail_cadence;
    sqlite3_stmt *pending_delete[5];
    uint8_t phase;
    uint8_t tombstone_next;
    uint8_t transaction_batch;
    bool applying;
    uint8_t minimum_duration_observed;
    uint8_t status;
    bool sequence_contiguous;
    bool has_end;
    uint32_t quality_flags;
    uint32_t scale_quality_flags;
    uint64_t last_sequence;
    uint64_t end_us;
    coffee_shot_scale_metrics_t scale_metrics;
    coffee_shot_preinfusion_t preinfusion;
    char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];
    uint8_t profile_trace_count;
};

static_assert(sizeof(ShotAdmissionState) <= 2U * 1024U,
              "shot staging metadata and statements must fit the PSRAM budget");

coffee_shot_store_t *s_active_store = nullptr;

ShotAdmissionState *admission(coffee_shot_store_t *store) {
    return static_cast<ShotAdmissionState *>(store->staging);
}
#if defined(COFFEE_SHOT_STORE_TESTING)
coffee_shot_store_test_insert_timing_fn s_test_insert_timing_hook = nullptr;
void *s_test_insert_timing_context = nullptr;
#endif

#if defined(COFFEE_SHOT_STORE_TESTING)
extern "C" bool coffee_shot_store_test_fail_admission_allocation();
#endif

#include "shot_store_admission_state.inc.hpp"

#if !defined(ESP_PLATFORM)
alignas(8) unsigned char s_host_sqlite_heap[kSqliteHeapBytes];
#endif

#include "shot_store_sqlite_transactions.inc.hpp"

#include "shot_store_schema.inc.hpp"

#include "shot_store_migrations.inc.hpp"

#include "shot_store_recipe_projection.inc.hpp"

#include "shot_store_shot_reads.inc.hpp"

#include "shot_store_pending_queries.inc.hpp"

}  // namespace

#include "shot_store_lifecycle.inc.hpp"

namespace {

#include "shot_store_write_helpers.inc.hpp"

}  // namespace

#include "shot_store_apply_event_transaction.inc.hpp"

namespace {

#include "shot_store_recipe_revision.inc.hpp"

}  // namespace

namespace {

#include "shot_store_admission_events.inc.hpp"

}  // namespace

#include "shot_store_event_api.inc.hpp"

#include "shot_store_recipe_api.inc.hpp"

#undef COFFEE_RECIPE_FIELDS

#include "shot_store_shot_api.inc.hpp"

namespace {

#include "shot_store_stop_learning.inc.hpp"

namespace {

#include "shot_store_temperature_learning.inc.hpp"
