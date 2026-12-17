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

#ifndef COFFEE_SHOT_SQLITE_HEAP_BYTES
#define COFFEE_SHOT_SQLITE_HEAP_BYTES (2U * 1024U * 1024U)
#endif
constexpr size_t kSqliteHeapBytes = COFFEE_SHOT_SQLITE_HEAP_BYTES;
static_assert(sizeof(coffee_shot_store_t) == 129 &&
    offsetof(coffee_shot_store_t, error) == 1, "storage status ABI");
static_assert(kSqliteHeapBytes <= INT32_MAX, "SQLite heap size");
constexpr uint32_t kMaximumOffset = 100000;
constexpr const char kUnspecifiedId[] = "unspecified";
#include "shot_store_driver.inc.hpp"

#if defined(COFFEE_SHOT_STORE_TESTING)
coffee_shot_store_test_insert_timing_fn s_test_insert_timing_hook = nullptr;
void *s_test_insert_timing_context = nullptr;
#endif

#if defined(COFFEE_SHOT_STORE_TESTING)
extern "C" bool coffee_shot_store_test_fail_admission_allocation();
#endif

extern "C" void *coffee_sql_stage(size_t bytes) {
#if defined(COFFEE_SHOT_STORE_TESTING)
    if (coffee_shot_store_test_fail_admission_allocation()) return nullptr;
#endif
#if defined(ESP_PLATFORM)
    return heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return calloc(1, bytes);
#endif
}

extern "C" void coffee_sql_free(void *memory, bool heap) {
#if defined(ESP_PLATFORM)
    (void)heap;
    heap_caps_free(memory);
#else
    // The host reserves the SQLite heap statically.
    if (!heap) free(memory);
#endif
}

#if !defined(ESP_PLATFORM)
alignas(8) unsigned char s_host_sqlite_heap[kSqliteHeapBytes];
#endif

#include "shot_store_sqlite_transactions.inc.hpp"

#include "shot_store_schema.inc.hpp"

#include "shot_store_recipe_projection.inc.hpp"

#include "shot_store_shot_reads.inc.hpp"

int validate_page(uint32_t offset, uint16_t limit, uint16_t maximum) {
    if (offset > kMaximumOffset || limit == 0 || limit > maximum) {
        return SQLITE_RANGE;
    }
    return SQLITE_OK;
}

}  // namespace

#include "shot_store_lifecycle.inc.hpp"

namespace {

#include "shot_store_write_helpers.inc.hpp"

}  // namespace

namespace {

#include "shot_store_recipe_revision.inc.hpp"

}  // namespace

#include "shot_store_event_api.inc.hpp"

#include "shot_store_recipe_api.inc.hpp"

#undef COFFEE_RECIPE_FIELDS

#include "shot_store_shot_api.inc.hpp"

namespace {

#include "shot_store_stop_learning.inc.hpp"

namespace {

#include "shot_store_temperature_learning.inc.hpp"
