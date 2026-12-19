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

}  // namespace

#include "shot_store_lifecycle.inc.hpp"

#ifndef ESP_PLATFORM
#include "shot_store_event_api.inc.hpp"
#endif
