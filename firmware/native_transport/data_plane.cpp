#include "coffee_text.h"
#include "data_plane.h"
#include "boot_resources.h"
#include "coffee_ble.h"
#include "display_capture.h"
#include "display_model.h"
#include "display_palette.h"
#include "display_bindings.hpp"
#include "ready_graph.h"
#include "builtin_protocol.h"
#include "ota_display.h"
#include "shot_recorder.h"
#include "shot_recipes.hpp"
#include "shot_storage.hpp"
#include "shot_sounds.h"
#include "resource_history.h"
#include "shot_store.h"
#include "coffee_sqlite_vfs.h"
#include "data_job_slot.h"
#include "brew_runtime.h"
#include "brew_safety.h"
#include "brew_observations.hpp"
#include "brew_pump_decision.hpp"
#include "pump_strength_state.hpp"
#include "pump_strength_protocol.h"
#include "pump_port_idf.hpp"
#include "data_plane_workers.hpp"

#include <math.h>
#include <inttypes.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <new>

#include "M5Unified.hpp"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdmmc_cmd.h"
#include "mbedtls/sha256.h"
#include "ota_transaction.h"
#include "usb_ota_poc.h"
#include "network_stream.h"
#include "esp_heap_caps.h"
#include "startup_diagnostics.h"
#include "display_timing.h"
#include "display_rotation_state.hpp"
#include "coffee_panic_record.h"
#include "coffee_ota_bootwatch.h"
#include "display_wifi.h"

extern "C" bool coffee_uart_control_auto_stop_cancel(uint32_t owner_id);
extern "C" bool coffee_uart_preinfusion_update(const char *shot_id,
    uint32_t generation, bool active, bool pump_enabled);
extern "C" const char coffee_release_payload_id[];
extern "C" const char coffee_firmware_version[];

// ESP-IDF and the final MicroPython executable compile this unit in
// different CMake directories. Keep indirect jump tables out of both
// copies so the linked task graph can follow every switch arm.
#if defined(ESP_PLATFORM) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("no-jump-tables")
#endif


namespace {

constexpr char kLogDirectory[] = "/sd/coffee-logs";
constexpr char kShotDataDirectory[] = "/sd/coffee-data";
constexpr uint32_t kFreshMs = COFFEE_TELEMETRY_FRESH_MS;
constexpr uint32_t kDisplayIdleMs = 30000;
constexpr uint64_t kCleaningChordWindowUs = COFFEE_BREW_GESTURE_WINDOW_US;
constexpr int16_t kNoGraphPoint = INT16_MIN;
constexpr size_t kCaptureQueueDepth = COFFEE_TELEMETRY_CAPACITY;
// Raw pressure/scale readings can arrive in batches after a storage wait.
// This buffer is in PSRAM; keep room for start, machine stop and tail close.
constexpr size_t kShotEventQueueDepth = 128;
constexpr size_t kShotJobQueueDepth = 8;
constexpr size_t kShotJobJsonBytes = COFFEE_SHOT_JOB_RESULT_MAX;
constexpr size_t kLogRequestQueueDepth = 4;
constexpr size_t kOtaQueueDepth = 2;
// The measured SQLite retry path needs 2 KiB more internal stack; see the
// linked Xtensa frame budget in tools/check_storage_startup_stack.py.
constexpr uint32_t kStorageTaskStackBytes = 8192;
constexpr char kStorageLogTag[] = "coffee_storage";

enum TelemetryInputKind : uint8_t {
    TELEMETRY_INPUT_CAPTURE = 1,
    TELEMETRY_INPUT_SCALE = 2,
    TELEMETRY_INPUT_PRESSURE = 3,
    TELEMETRY_INPUT_BREW_LIFECYCLE = 4,
    TELEMETRY_INPUT_BREW_PROFILE = 5,
};

struct TelemetryBrewLifecycleInput : coffee_recipe_event_t {
    union {
        char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];
        coffee_profile_trace_entry_t pump_on;
    };
};
static_assert(sizeof(TelemetryBrewLifecycleInput) <= 120, "bounded lifecycle queue item");

struct TelemetryInput {
    uint8_t kind;
    union {
        coffee_capture_record_t capture;
        coffee_shot_scale_event_t scale;
        coffee_pressure_event_t pressure;
        TelemetryBrewLifecycleInput brew_lifecycle;
        struct {
            uint64_t at_us;
            char shot_id[COFFEE_SHOT_ID_BYTES];
            coffee_profile_trace_entry_t entry;
        } brew_profile;
    } value;
};

QueueHandle_t s_telemetry_queue = nullptr;
QueueHandle_t s_shot_event_queue = nullptr;
QueueHandle_t s_shot_job_queue = nullptr;
ShotRecipes s_recipes;
PumpOwner s_pump;
coffee_pump_link_status_t s_pump_link_status = {};
coffee_pressure_status_t s_pressure_status = {};
QueueHandle_t s_log_queue = nullptr;
QueueHandle_t s_ota_queue = nullptr;
TaskHandle_t s_pump_strength_task = nullptr;
// Reserved under s_lock by the submitting caller, then owned by storage_task
// until synchronization completes. Queue entries carry only small descriptors.
// Startup persists both telemetry milestones from the creating task.
// No flash, NVS, or formatting runs on the telemetry task's stack.
StaticSemaphore_t s_telemetry_startup_storage = {};
SemaphoreHandle_t s_telemetry_startup = nullptr;
TaskHandle_t s_display_task = nullptr;
TaskHandle_t s_touch_task = nullptr;
bool s_display_task_ready = false;
uint8_t s_display_touch_awake = 1;
uint32_t s_display_button_wake_pending = 0;
SemaphoreHandle_t s_display_capture_mutex = nullptr;
SemaphoreHandle_t s_display_ui_mutex = nullptr;
StaticSemaphore_t s_control_owner_wakeup_storage = {};
SemaphoreHandle_t s_control_owner_wakeup = nullptr;
static_assert(sizeof(coffee_display_ui_graph_t) ==
              COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES +
                  5U * COFFEE_DISPLAY_UI_GRAPH_BINS,
              "compact display traces must fit the bounded graph sidecar");
coffee_display_profile_t s_display_profile = {};
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

void pump_strength_notify_worker() {
    TaskHandle_t task = nullptr;
    portENTER_CRITICAL(&s_lock);
    task = s_pump_strength_task;
    portEXIT_CRITICAL(&s_lock);
    if (task != nullptr) xTaskNotifyGive(task);
}

char s_data_plane_start_error[144] = {};
coffee_data_plane_status_t s_status = {};
coffee_machine_snapshot_t s_snapshot = {};
uint64_t s_machine_powered_at_us = 0;
// Bulk event records live in PSRAM; s_lock remains internal for synchronization.
coffee_machine_event_ring_t *s_machine_event_ring = nullptr;
coffee_touch_event_ring_t s_touch_event_ring = {};
// Opaque crypto driver context for the storage worker.
mbedtls_sha256_context s_usb_ota_poc_receive_hash = {};

uint64_t now_us() {
    return static_cast<uint64_t>(esp_timer_get_time());
}

/*
 * These owner units stay in this translation unit to preserve the existing
 * s_lock, shared snapshots, task order, and storage/OTA transaction spans.
 */
#include "data_plane_display_helpers.inc.hpp"
#include "data_plane_record_queue.inc.hpp"
struct InternalHeapSample {
    uint32_t free_bytes;
    uint32_t largest_block;
};

InternalHeapSample internal_heap_sample() {
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    return {
        static_cast<uint32_t>(heap_caps_get_free_size(caps)),
        static_cast<uint32_t>(heap_caps_get_largest_free_block(caps)),
    };
}
#include "data_plane_storage_failures.inc.hpp"
#include "data_plane_ota_state.inc.hpp"
#include "data_plane_shot_store_init.inc.hpp"
#include "data_plane_shot_store_events.inc.hpp"

#include "usb_receiver.inc.hpp"

// Keep capture-record scratch out of the storage loop frame that dispatches OTA.
#include "data_plane_storage_worker.inc.hpp"

#include "data_plane_machine_events.inc.hpp"
#include "data_plane_display_temperature_profile.inc.hpp"
#include "data_plane_telemetry_state.inc.hpp"
#include "data_plane_brew_pump_observations.inc.hpp"
#include "data_plane_telemetry_shot_lifecycle.inc.hpp"
#include "data_plane_telemetry_cleaning_state.inc.hpp"
#include "data_plane_telemetry_handoffs.inc.hpp"
#include "data_plane_telemetry_thermal_history.inc.hpp"
#include "data_plane_telemetry_publish.inc.hpp"
#include "data_plane_gicar_parser.inc.hpp"
#include "data_plane_telemetry_cleaning_edges.inc.hpp"
#include "data_plane_gicar_egress.inc.hpp"
#include "data_plane_lcc_parser.inc.hpp"
#include "data_plane_telemetry_dispatch.inc.hpp"
#include "data_plane_brew_lifecycle_events.inc.hpp"
#include "data_plane_telemetry_queue_drops.inc.hpp"
#include "data_plane_pump_live_projection.inc.hpp"


#include "data_plane_pump_owner.inc.hpp"

#include "data_plane_telemetry_worker.inc.hpp"

#include "data_plane_startup.inc.hpp"

#include "data_plane_display_owner.inc.hpp"

#include "data_plane_display_api.inc.hpp"

// The display and internal I2C bus remain owned by native tasks across VM resets.
extern "C" void coffee_board_begin(void) {
    auto config = M5.config();
    config.external_display_value = 0;
    M5.begin(config);
    M5.Power.setExtOutput(config.output_power);
    M5.Display.setRotation(1);
}

// Synchronous board operations. The Rust startup owner serializes calls,
// holds all unclaimed resources and decides when a worker can run.
extern "C" void coffee_start_heap(InternalHeapSample *out) {
    *out = internal_heap_sample();
}

extern "C" const char *coffee_start_failure(const char *stage, const InternalHeapSample *before) {
    record_data_plane_start_allocation_failure(stage, *before, internal_heap_sample());
    return s_data_plane_start_error;
}

extern "C" void coffee_start_initialize() {
    portENTER_CRITICAL(&s_lock);
    s_data_plane_start_error[0] = '\0';
    coffee_drive_init(&s_pump, &s_pump_link_status);
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_start_capture_lock() {
    s_display_capture_mutex = xSemaphoreCreateMutex();
    return s_display_capture_mutex != nullptr;
}

extern "C" bool coffee_start_ui_lock() {
    s_display_ui_mutex = xSemaphoreCreateMutex();
    return s_display_ui_mutex != nullptr;
}

extern "C" bool coffee_start_ring() {
    s_machine_event_ring = static_cast<coffee_machine_event_ring_t *>(
        heap_caps_calloc(1, sizeof(coffee_machine_event_ring_t),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return s_machine_event_ring != nullptr;
}

extern "C" int32_t coffee_start_target() {
    nvs_handle_t handle;
    if (nvs_open("coffee", NVS_READONLY, &handle) != ESP_OK) return -1;
    int32_t value = -1;
    const esp_err_t result = nvs_get_i32(handle, "target_tenths", &value);
    nvs_close(handle);
    return result == ESP_OK ? value : -1;
}

extern "C" void coffee_start_reset_capture() {
    if (display_capture_take(portMAX_DELAY)) {
        coffee_display_capture_open_locked(false);
        xSemaphoreGive(s_display_capture_mutex);
    }
}

extern "C" void coffee_start_bind(void *events, void *jobs, void *logs, void *ota) {
    s_shot_event_queue = static_cast<QueueHandle_t>(events);
    s_shot_job_queue = static_cast<QueueHandle_t>(jobs);
    s_log_queue = static_cast<QueueHandle_t>(logs);
    s_ota_queue = static_cast<QueueHandle_t>(ota);
    portENTER_CRITICAL(&s_lock);
    coffee_boot_bind_locked(&s_snapshot, &s_status, &s_brew_observations,
                            &s_pump, &s_recipes, kShotEventQueueDepth, now_us());
    s_machine_powered_at_us = 0;
    s_display_task_ready = false;
    __atomic_store_n(&s_display_button_wake_pending, 0, __ATOMIC_RELEASE);
    coffee_touch_event_ring_init(&s_touch_event_ring);
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_start_unbind() {
    s_shot_event_queue = s_shot_job_queue = nullptr;
    s_log_queue = s_ota_queue = nullptr;
}

extern "C" void coffee_start_publish(void *queue) {
    __atomic_store_n(&s_telemetry_queue, static_cast<QueueHandle_t>(queue), __ATOMIC_RELEASE);
}

extern "C" bool coffee_start_storage(void *context) {
    static StorageDriver driver = {kStorageIoBufferBytes, COFFEE_SHOT_QUERY_BYTES, nullptr};
    driver.context = context;
    if (xTaskCreate(coffee_storage_task, "coffee_storage", kStorageTaskStackBytes,
                    &driver, tskIDLE_PRIORITY + 1, nullptr) == pdPASS) return true;
    driver.context = nullptr;
    return false;
}

extern "C" bool coffee_start_gate() {
    s_telemetry_startup = xSemaphoreCreateCountingStatic(2, 0, &s_telemetry_startup_storage);
    return s_telemetry_startup != nullptr;
}

extern "C" bool coffee_start_reader(void *context) {
    static TelemetryDriver driver = {nullptr, kCleaningChordWindowUs};
    driver.context = context;
    if (xTaskCreate(coffee_telemetry_task, "coffee_telemetry", 4096,
                    &driver, tskIDLE_PRIORITY + 5, nullptr) == pdPASS) return true;
    driver.context = nullptr;
    return false;
}

extern "C" bool coffee_start_wait() {
    return xSemaphoreTake(s_telemetry_startup, portMAX_DELAY) == pdTRUE;
}

extern "C" bool coffee_start_touch() {
    return xTaskCreate(coffee_touch_task, "coffee_touch", 3072,
                       const_cast<coffee_touch_driver_t *>(&touch_driver),
                       tskIDLE_PRIORITY + 2, &s_touch_task) == pdPASS;
}

extern "C" void coffee_start_touch_ready(bool ready) {
    portENTER_CRITICAL(&s_lock);
    s_status.touch_input_available = ready;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_start_display() {
    return xTaskCreate(coffee_display_timing::coffee_display_task, "coffee_display", 4096,
                       const_cast<coffee_display_timing::Driver *>(&panel_driver),
                       tskIDLE_PRIORITY + 2, &s_display_task) == pdPASS;
}

extern "C" void *coffee_start_pump() {
    TaskHandle_t task = nullptr;
    if (xTaskCreate(coffee_pump_task, "coffee_pump_strength", kPumpStrengthTaskStackBytes,
                    const_cast<coffee_pump_driver_t *>(&s_port_driver),
                    tskIDLE_PRIORITY + 2, &task) != pdPASS) return nullptr;
    return task;
}

extern "C" bool coffee_start_pump_ready(void *task) {
    portENTER_CRITICAL(&s_lock);
    s_pump_strength_task = static_cast<TaskHandle_t>(task);
    const bool wake = coffee_drive_worker_created(&s_pump, task != nullptr);
    portEXIT_CRITICAL(&s_lock);
    return wake;
}

extern "C" bool coffee_data_plane_control_owner_wake_init(void) {
    if (s_control_owner_wakeup != nullptr) return true;
    s_control_owner_wakeup = xSemaphoreCreateBinaryStatic(
        &s_control_owner_wakeup_storage);
    return s_control_owner_wakeup != nullptr;
}

extern "C" bool coffee_wake_ready(void) {
    return s_control_owner_wakeup != nullptr;
}

extern "C" void coffee_wake_give(void) {
    (void)xSemaphoreGive(s_control_owner_wakeup);
}

extern "C" uint8_t coffee_wake_phase(void) {
    portENTER_CRITICAL(&s_lock);
    const uint8_t phase = s_status.shot_live.phase;
    portEXIT_CRITICAL(&s_lock);
    return phase;
}

extern "C" void coffee_wake_take(int32_t timeout_ms) {
    TickType_t timeout = portMAX_DELAY;
    if (timeout_ms >= 0) {
        timeout = pdMS_TO_TICKS((uint32_t)timeout_ms);
        if (timeout_ms > 0 && timeout == 0) timeout = 1;
    }
    (void)xSemaphoreTake(s_control_owner_wakeup, timeout);
}

extern "C" void coffee_data_plane_startup_confirmed(void) {
    coffee_startup_diagnostics_confirmed();
}

#include "data_plane_identity_api.inc.hpp"

#include "data_plane_brew_api.inc.hpp"

#include "data_plane_storage_status_api.inc.hpp"

#include "data_plane_target_api.inc.hpp"

#include "data_plane_shot_storage_api.inc.hpp"

#include "data_plane_pump_flow_api.inc.hpp"

#include "data_plane_ota_api.inc.hpp"
