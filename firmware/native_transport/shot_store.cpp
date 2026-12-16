#include "coffee_text.h"
#include "shot_store.h"
#include "storage_commands.h"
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
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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
enum : unsigned {
    kTestInsertSample = 1U,
    kTestInsertScale = 2U,
    kTestInsertPressure = 3U,
    kTestInsertThermal = 4U,
};

#include "shot_store_driver.inc.hpp"

struct ShotAdmissionState {
    alignas(8) uint8_t owner[COFFEE_SQL_STORAGE_BYTES];
    coffee_staged_shot_t row;
    Statement sample_insert;
    Statement thermal_insert_pending;
    Statement thermal_insert_durable;
    Statement thermal_owner_check;
    Statement thermal_orphan_check;
    Statement thermal_orphan_delete;
    Statement scale_insert;
    Statement pressure_insert;
    Statement durable_sequence;
    Statement durable_pressure_sequence_update;
    Statement heat_insert;
    Statement heat_read;
    Statement heat_invalidate;
    Statement shot_insert;
    Statement samples_copy;
    Statement thermal_samples_copy;
    Statement late_samples_copy;
    Statement pressure_aggregate;
    Statement scale_aggregate;
    Statement tail_cadence;
    Statement pending_delete[5];
};

static_assert(sizeof(ShotAdmissionState) <= 2U * 1024U,
              "shot staging metadata and statements must fit the PSRAM budget");

ShotAdmissionState *admission(coffee_shot_store_t *store) {
    return current(store) ? static_cast<ShotAdmissionState *>(
        coffee_db_resource(store->session, COFFEE_DB_SCRATCH)) : nullptr;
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
