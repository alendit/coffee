#include "coffee_text.h"
#include "data_plane.h"
#include "coffee_ble.h"
#include "display_capture.h"
#include "display_model.h"
#include "display_bindings.hpp"
#include "ready_graph.h"
#include "builtin_protocol.h"
#include "gicar_egress_parser.hpp"
#include "ota_display.h"
#include "shot_recorder.h"
#include "shot_sounds.h"
#include "shot_json.h"
#include "resource_history.h"
#include "shot_store.h"
#include "stop_learning_queue.h"
#include "coffee_sqlite_vfs.h"
#include "data_job_slot.h"
#include "brew_elf_check.h"
#include "brew_asset_transaction.h"
#include "native_module_loader.h"
#include "brew_runtime.h"
#include "brew_safety.h"
#include "brew_observations.hpp"
#include "brew_pump_decision.hpp"
#include "pump_strength_state.hpp"
#include "pump_strength_protocol.h"
#include "pump_strength_transaction.hpp"
#include "pump_strength_interface.hpp"
#include "pump_strength_transport.hpp"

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
#include "ota_journal.h"
#include "usb_ota_poc_nvs.h"
#include "ota_image_identity.h"
#include "network_stream.h"
#include "esp_heap_caps.h"
#include "startup_diagnostics.h"
#include "display_timing.h"
#include "display_rotation_state.hpp"
#include "coffee_panic_record.h"
#include "coffee_ota_bootwatch.h"

extern "C" bool coffee_uart_storage_pop(coffee_capture_record_t *record);
extern "C" void coffee_uart_storage_queue_snapshot(uint32_t *depth,
                                                      uint32_t *high_water,
                                                      uint32_t *dropped);
extern "C" bool coffee_uart_control_auto_stop_cancel(uint32_t owner_id);
extern "C" bool coffee_uart_preinfusion_update(const char *shot_id,
    uint32_t generation, bool active, bool pump_enabled);
extern "C" const char coffee_release_payload_id[];
extern "C" const char coffee_firmware_version[];

namespace {

bool brew_asset_take();

enum : uint8_t {
    kPendingBrewTerminalEmpty = 0,
    kPendingBrewTerminalQueued = 1,
    kPendingBrewTerminalDeferred = 2,
};

constexpr char kLogDirectory[] = "/sd/coffee-logs";
constexpr char kShotDataDirectory[] = "/sd/coffee-data";
constexpr char kShotDatabasePath[] = "/sd/coffee-data/coffee.sqlite3";
constexpr char kBrewDirectory[] = COFFEE_NATIVE_MODULE_SD_ROOT "/brew";
constexpr char kBrewAlgorithmPath[] = COFFEE_NATIVE_MODULE_SD_ROOT "/brew/algorithm.so";
constexpr char kBrewAlgorithmTempPath[] = COFFEE_NATIVE_MODULE_SD_ROOT "/brew/algorithm.so.tmp";
constexpr char kBrewAlgorithmBackupPath[] = COFFEE_NATIVE_MODULE_SD_ROOT "/brew/algorithm.so.prev";
constexpr uint32_t kBrewAlgorithmMaxBytes = 256U * 1024U;
constexpr uint64_t kMaxLogBytes = 100ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxFileBytes = 8ULL * 1024ULL * 1024ULL;
constexpr uint32_t kFreshMs = 5000;
constexpr uint32_t kDisplayIdleMs = 30000;
constexpr uint64_t kCleaningChordWindowUs = COFFEE_BREW_GESTURE_WINDOW_US;
constexpr int16_t kNoGraphPoint = INT16_MIN;
constexpr size_t kCaptureQueueDepth = 128;
// Raw pressure/scale readings can arrive in batches after a storage wait.
// This buffer is in PSRAM; keep room for start, machine stop and tail close.
constexpr size_t kShotEventQueueDepth = 128;
constexpr size_t kShotJobQueueDepth = 8;
constexpr size_t kShotJobJsonBytes = COFFEE_SHOT_JOB_RESULT_MAX;
constexpr uint8_t kJobRecipe = 5;
constexpr uint8_t kJobShot = 6;
constexpr size_t kLogRequestQueueDepth = 4;
constexpr size_t kJobSlots = 8;
constexpr size_t kOtaQueueDepth = 2;
// The measured SQLite retry path needs 2 KiB more internal stack; see the
// linked Xtensa frame budget in tools/check_storage_startup_stack.py.
constexpr uint32_t kStorageTaskStackBytes = 8192;
constexpr uint32_t kStorageTaskStackReserveBytes = 2048;
constexpr size_t kStorageIoBufferBytes = 2048;
constexpr size_t kCaptureJsonLineBufferBytes = 1536;
static_assert(kCaptureJsonLineBufferBytes <= kStorageIoBufferBytes,
              "capture JSONL line must fit the storage owner scratch");
constexpr uint32_t kStorageYieldIntervalBytes = 64U * 1024U;
constexpr size_t kOtaDmaBufferBytes = 4U * 1024U;
constexpr uint32_t kOtaHttpBatchMaxBytes = 1024U * 1024U;
constexpr uint8_t kOtaIdle = coffee_ota_display::kIdle;
constexpr uint8_t kOtaQueued = coffee_ota_display::kQueued;
constexpr uint8_t kOtaReceiving = coffee_ota_display::kReceiving;
constexpr uint8_t kOtaVerifying = coffee_ota_display::kVerifying;
constexpr uint8_t kOtaStaged = coffee_ota_display::kStaged;
constexpr uint8_t kOtaActivating = coffee_ota_display::kActivating;
constexpr uint8_t kOtaRebooting = coffee_ota_display::kRebooting;
constexpr uint8_t kOtaFailed = coffee_ota_display::kFailed;
constexpr uint8_t kOtaConfirmed = coffee_ota_display::kConfirmed;
constexpr uint8_t kOtaCommandBegin = 1;
constexpr uint8_t kOtaCommandComplete = 3;
constexpr uint8_t kOtaCommandActivate = 4;
constexpr uint8_t kOtaCommandConfirm = 5;
constexpr uint8_t kOtaCommandStream = 6;
constexpr uint8_t kOtaCommandCandidateRestore = 7;
constexpr uint8_t kOtaCommandPocProvision = 8;
constexpr uint8_t kOtaCommandPocActivate = 9;
constexpr uint8_t kOtaCommandPocReceiveBegin = 10;
constexpr uint8_t kOtaCommandPocReceiveWrite = 11;
constexpr uint8_t kOtaCommandPocReceiveFinish = 12;
constexpr uint8_t kOtaCommandPocReceiveAbort = 13;
constexpr uint8_t kOtaCommandPocReceiveHttpStream = 14;
constexpr char kStorageLogTag[] = "coffee_storage";

struct OtaCommand {
    uint32_t job_id;
    uint32_t size_bytes;
    uint32_t offset;
    uint32_t length;
    int socket_fd;
    uint16_t prefix_length;
    uint8_t kind;
    uint8_t poc_target_slot;
    bool machine_off;
    bool poc_http;
    uint32_t expected_generation;
    char transaction_id[COFFEE_OTA_ID_BYTES];
    char sha256[COFFEE_OTA_ID_BYTES];
    char release_id[COFFEE_OTA_ID_BYTES];
    uint8_t *poc_buffer;
    uint32_t poc_lease;
    bool fail_candidate_boot;
};
static_assert(sizeof(OtaCommand) <= 256, "OTA queue descriptors must stay off large stack frames");

constexpr uint16_t rgb565(uint32_t rgb) {
    return static_cast<uint16_t>((((rgb >> 19U) & 0x1fU) << 11U) |
                                 (((rgb >> 10U) & 0x3fU) << 5U) |
                                 ((rgb >> 3U) & 0x1fU));
}

constexpr uint16_t kDisplayBackground = rgb565(0x161616);
constexpr uint16_t kDisplayText = rgb565(0xedf4ef);
constexpr uint16_t kDisplayMuted = rgb565(0xa7b8b4);
constexpr uint16_t kDisplayLine = rgb565(0x334449);
constexpr uint16_t kDisplayAccent = rgb565(0x9fe0c0);
constexpr uint16_t kDisplayAmber = rgb565(0xffbd70);
constexpr uint16_t kDisplayError = rgb565(0xff7c7c);

struct LogRequest {
    uint32_t job_id;
    uint32_t offset;
    uint16_t length;
    char name[COFFEE_LOG_NAME_BYTES];
};

struct ResourceHistoryBuffer {
    uint16_t length;
    uint8_t line[COFFEE_RESOURCE_LOG_LINE_MAX_BYTES];
};
static_assert(sizeof(ResourceHistoryBuffer) <= 2052,
              "resource history queue payload must remain bounded");

enum TelemetryInputKind : uint8_t {
    TELEMETRY_INPUT_CAPTURE = 1,
    TELEMETRY_INPUT_SCALE = 2,
    TELEMETRY_INPUT_PRESSURE = 3,
    TELEMETRY_INPUT_BREW_LIFECYCLE = 4,
    TELEMETRY_INPUT_BREW_PROFILE = 5,
};

struct TelemetryBrewLifecycleInput {
    uint8_t kind;
    uint8_t terminal_status;
    uint8_t thermal_close_reason;
    uint8_t reserved;
    uint64_t at_us;
    char provisional_shot_id[COFFEE_SHOT_ID_BYTES];
    union {
        coffee_profile_trace_entry_t pump_on;
        char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];
    };
};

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

union ShotQueryResult {
    coffee_shot_review_t review;
    coffee_shot_recipe_t recipe;
    coffee_shot_recipe_page_t recipe_page;
    coffee_shot_record_t shot;
    coffee_shot_page_t shot_page;
    coffee_shot_statistics_page_t shot_statistics_page;
    coffee_shot_sample_page_t sample_page;
    coffee_shot_scale_page_t scale_page;
    coffee_shot_pressure_page_t pressure_page;
    coffee_pump_flow_debug_page_t flow_debug_page;
    coffee_stop_learning_state_t stop_learning;
    coffee_temperature_learning_state_t temperature_learning;
    // Close fitting and queries run serially on the storage owner. Keep the
    // fit's values beside its page in this existing PSRAM scratch allocation,
    // rather than retaining them on the stack across nested SQLite calls.
    struct {
        coffee_shot_sample_page_t sample_page;
        coffee_temperature_model_fit_t fit;
        coffee_temperature_model_fit_t best;
        coffee_temperature_model_fit_t candidate;
        coffee_temperature_learning_state_t learned;
        coffee_temperature_learning_state_t prior;
        coffee_shot_record_t detail;
    } temperature_fit;
};

QueueHandle_t s_telemetry_queue = nullptr;
// Queue control remains internal for cache-disabled FreeRTOS operation. The
// item array is accessed only by task-context capture/telemetry code, never an
// ISR or DMA; those tasks do not run during flash cache-disabled sections.
DRAM_ATTR StaticQueue_t s_telemetry_queue_control = {};
DRAM_ATTR uint8_t *s_telemetry_queue_storage = nullptr;
int32_t s_scale_input_depth = 0;
uint32_t s_scale_input_high_water = 0;
uint32_t s_scale_input_dropped = 0;
uint64_t s_scale_input_drop_first_us = 0;
uint64_t s_scale_input_drop_last_us = 0;
int32_t s_pressure_input_depth = 0;
uint32_t s_pressure_input_high_water = 0;
uint32_t s_pressure_input_dropped = 0;
uint64_t s_pressure_input_drop_first_us = 0;
uint64_t s_pressure_input_drop_last_us = 0;
QueueHandle_t s_shot_event_queue = nullptr;
DRAM_ATTR StaticQueue_t s_shot_event_queue_control = {};
DRAM_ATTR uint8_t *s_shot_event_queue_storage = nullptr;
QueueHandle_t s_shot_job_queue = nullptr;
StaticQueue_t s_shot_job_queue_control = {};
uint8_t *s_shot_job_queue_storage = nullptr;
ShotQueryResult *s_shot_query_result = nullptr;
char *s_shot_job_json = nullptr;
coffee_temperature_model_fit_workspace_t s_temperature_model_fit_workspace = {};
coffee_shot_store_t s_shot_store = {};
coffee_stop_learning_state_t s_stop_learning_state = {};
bool s_stop_learning_loaded = false;
bool s_stop_learning_pending = false;
uint32_t s_stop_learning_outstanding = 0;
coffee_temperature_learning_state_t s_temperature_learning_state = {};
coffee_temperature_learning_runtime_status_t s_temperature_learning_status = {};
bool s_temperature_learning_loaded = false;
bool s_temperature_learning_pending = false;
uint32_t s_temperature_learning_outstanding = 0;
bool s_temperature_learning_reset_unresolved = false;
char s_temperature_learning_error[COFFEE_SHOT_ERROR_BYTES] = {};
uint32_t s_temperature_learning_reset_epoch = 1;
char s_stop_learning_error[COFFEE_SHOT_ERROR_BYTES] = {};
coffee_shot_recipe_t s_selected_recipe = {};
coffee_shot_recipe_t s_live_recipe = {};
coffee_shot_recipe_t s_native_request_recipe = {};
coffee_profile_program_t s_selected_recipe_program = {};
coffee_profile_program_t s_live_recipe_program = {};
coffee_profile_program_t s_native_request_recipe_program = {};
coffee_profile_program_t s_storage_recipe_program = {};
float s_selected_profile_yield_g = 0.0f;
float s_request_profile_yield_g = 0.0f;
float s_live_profile_yield_g = 0.0f;
coffee_brew_pump_decision_status_t s_profile_decision = {};
uint64_t s_stage_shot_start_us = 0;
uint32_t s_stage_start_ms[COFFEE_RECIPE_PROFILE_STAGES] = {};
uint8_t s_stage_entries = 0;
uint64_t s_display_stop_start_us = 0;
char s_display_stop_reason[COFFEE_SHOT_STOP_REASON_BYTES] = {};
char s_native_request_shot_id[COFFEE_SHOT_ID_BYTES] = {};
uint64_t s_native_admission_us = 0;
coffee_brew_request_snapshot_t s_native_request_snapshot = {};
TelemetryBrewLifecycleInput s_pending_brew_terminal = {};
uint8_t s_pending_brew_terminal_state = kPendingBrewTerminalEmpty;
coffee_pump_strength_state_t s_pump_strength = {};
coffee_pump_flow_model_t s_pump_flow_model = {};
coffee_pump_flow_learning_state_t s_pump_flow_learning_state = {};
coffee_pump_flow_debug_slot_t *s_pump_flow_debug_slots = nullptr;
bool s_pump_flow_debug_enabled = false;
uint32_t s_pump_flow_debug_dropped_shots = 0;
uint32_t s_pump_flow_debug_dropped_decisions = 0;
uint32_t s_pump_flow_debug_dropped_commands = 0;
uint32_t s_pump_flow_debug_storage_errors = 0;
char s_pump_flow_debug_error[64] = {};
char s_pump_flow_learning_completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
uint32_t s_pump_flow_learning_completed_revision = UINT32_MAX;
coffee_pump_flow_shot_fit_t s_pump_flow_completed_fit = {};
uint32_t s_pump_flow_model_revision = 0;
PumpAutoStopHandoff s_pump_auto_stop_handoff = {};
coffee_pump_link_status_t s_pump_link_status = {};
coffee_pressure_status_t s_pressure_status = {};
bool s_pump_startup_telemetry_safe = false;
bool s_pump_strength_initialized = false;
bool s_live_recipe_valid = false;
bool s_native_request_recipe_valid = false;
uint64_t s_native_request_us = 0;
bool s_shot_store_ready = false;
uint64_t s_shot_store_retry_at_us = 0;
uint32_t s_shot_event_queue_high_water = 0;
uint32_t s_shot_events_dropped = 0;
uint32_t s_shot_admission_dropped = 0;
uint32_t s_shot_loss_generation = 0;
uint32_t s_shot_loss_revision = 0;
uint32_t s_shot_loss_ack_generation = 0;
bool s_shot_loss_pending = false;
coffee_shot_loss_t s_shot_loss = {};
QueueHandle_t s_log_queue = nullptr;
QueueHandle_t s_resource_free_queue = nullptr;
QueueHandle_t s_resource_ready_queue = nullptr;
ResourceHistoryBuffer *s_resource_buffers[2] = {};
QueueHandle_t s_ota_queue = nullptr;
TaskHandle_t s_storage_task = nullptr;
TaskHandle_t s_pump_strength_task = nullptr;
// Only storage_task receives or uses these; hash and backup operations are serial.
OtaCommand s_storage_ota_command = {};
// Reserved under s_lock by the submitting caller, then owned by storage_task
// until synchronization completes. Queue entries carry only small descriptors.
uint8_t s_ota_batch_buffer[512] = {};
bool s_ota_batch_in_use = false;
// The storage task serializes capture JSONL writes and OTA backup reads through
// this scratch, avoiding a 1536-byte automatic buffer in its startup frame.
uint8_t s_storage_io_buffer[kStorageIoBufferBytes] = {};
TaskHandle_t s_telemetry_task = nullptr;
TaskHandle_t s_display_task = nullptr;
TaskHandle_t s_touch_task = nullptr;
bool s_display_task_ready = false;
bool s_touch_task_ready = false;
uint8_t s_display_touch_awake = 1;
coffee_display_geometry_t s_display_geometry = {
    COFFEE_DISPLAY_DEFAULT_ROTATION, COFFEE_DISPLAY_LANDSCAPE_WIDTH,
    COFFEE_DISPLAY_LANDSCAPE_HEIGHT, 1};
coffee_display_rotation::State s_display_rotation_state;
bool s_display_rotation_initialized = false;
bool s_display_ui_wake_pending = false;
bool s_display_button_wake_pending = false;
uint64_t s_display_ui_wake_deadline_us = 0;
SemaphoreHandle_t s_display_capture_mutex = nullptr;
SemaphoreHandle_t s_display_ui_mutex = nullptr;
StaticSemaphore_t s_control_owner_wakeup_storage = {};
SemaphoreHandle_t s_control_owner_wakeup = nullptr;
uint32_t s_control_owner_wake_reasons = 0;
coffee_display_capture::Slot s_display_capture_slot = {};
bool s_display_capture_available = false;
bool s_display_has_presented = false;
uint32_t s_display_presented_generation = 0;
uint64_t s_display_presented_at_us = 0;
char s_display_ota_rebooting_ack[COFFEE_OTA_ID_BYTES] = {};
coffee_display_ui_command_t *s_display_ui_storage = nullptr;
coffee_display_ui_command_t *s_display_ui_parse_buffer = nullptr;
coffee_display_ui_command_t *s_display_ui_commands[2] = {};
coffee_display_ui_graph_t *s_display_ui_graph_storage = nullptr;
coffee_display_ui_graph_t *s_display_ui_graph_parse_buffer = nullptr;
coffee_display_ui_graph_t *s_display_ui_graph_commands[2] = {};
bool s_display_ui_storage_attempted = false;
bool s_display_ui_storage_available = false;
static_assert(sizeof(coffee_display_ui_command_t) *
              COFFEE_DISPLAY_UI_MAX_COMMANDS <= 16384,
              "one display UI mailbox must remain below 16 KiB");
static_assert(sizeof(coffee_display_ui_graph_t) ==
              COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES +
                  5U * COFFEE_DISPLAY_UI_GRAPH_BINS,
              "compact display traces must fit the bounded graph sidecar");
uint16_t s_display_ui_command_counts[2] = {};
uint32_t s_display_ui_geometry_generations[2] = {};
uint8_t s_display_ui_active_buffer = 0;
bool s_display_ui_available = false;
coffee_display_model_t s_display_model = {};
coffee_display_frame_t s_display_context = {};
bool s_display_model_available = false;
coffee_display_profile_t s_display_profile = {};
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
uint8_t s_sound_volume = COFFEE_SOUND_DEFAULT_VOLUME;
coffee_display_timing::SleepSettings s_display_sleep_settings =
    coffee_display_timing::kDefaultSleepSettings;
bool s_sound_muted = false;

void pump_strength_copy_status(
    const coffee_pump_strength_state_t &source,
    coffee_pump_strength_status_t *destination) {
    if (destination == nullptr) return;
    memset(destination, 0, sizeof(*destination));
    destination->idle_generation = source.idle_generation;
    destination->desired_generation = source.desired_generation;
    destination->selected_recipe_revision = source.selected_recipe_revision;
    destination->pending_recipe_revision = source.pending_recipe_revision;
    destination->worker_available = source.worker_available;
    destination->shot_active = source.shot_active;
    destination->selected_percent = source.selected_percent;
    destination->shot_recipe_percent = source.shot_recipe_percent;
    destination->pending_override = source.pending_override;
    destination->pending_percent = source.pending_percent;
    destination->idle_request_valid = source.idle_request_valid;
    destination->idle_apply_pending = source.idle_apply_pending;
    destination->active_override = source.active_override;
    destination->active_override_percent = source.active_override_percent;
    destination->set_ack_uncertain = source.set_ack_uncertain;
    destination->recovery_pending = source.recovery_pending;
    destination->desired_valid = source.desired_valid;
    destination->desired_percent = source.desired_percent;
    destination->acknowledged_valid = source.acknowledged_valid;
    destination->acknowledged_percent = source.acknowledged_percent;
    destination->readiness = source.readiness;
    destination->frequency_valid = source.frequency_valid;
    destination->frequency_hz = source.frequency_hz;
    destination->calibration_ready = source.calibration_ready;
    destination->reset_once = source.reset_once;
    destination->flow_enabled = source.flow_enabled;
    destination->flow_shot_enabled = source.flow.enabled;
    destination->flow_target_valid = source.flow.target_valid;
    destination->flow_observed_valid = source.flow.observed_valid;
    destination->flow_prediction_valid =
        source.flow.state == COFFEE_PUMP_FLOW_TRACKING &&
        isfinite(source.flow.predicted_flow_g_s);
    destination->flow_at_limit = source.flow.at_limit;
    destination->flow_pressure_inhibited = source.flow.pressure_limited;
    destination->flow_pressure_limited = source.flow.pressure_limited;
    destination->flow_ramp_complete = source.flow.ramp_complete;
    destination->flow_effective_pressure_limit_mbar =
        source.flow.effective_pressure_limit_mbar;
    destination->flow_estimated_opv_mbar = source.flow.estimated_opv_mbar;
    destination->flow_change_pending = source.shot_active &&
        !coffee_pump_flow_settings_equal(&source.flow_settings,
                                         &source.flow.settings);
    destination->flow_state = source.flow.state;
    destination->flow_reason = source.flow.reason;
    destination->flow_delay_ms = source.flow_delay_ms;
    destination->flow_shot_delay_ms = source.flow.delay_ms;
    destination->flow_revision = source.flow_revision;
    destination->flow_shot_revision = source.flow_shot_revision;
    destination->flow_sample_received_us = source.flow.last_sample_us;
    destination->flow_ramp_complete_us = source.flow.ramp_complete_us;
    destination->flow_target_output_g = source.flow.target_output_g;
    destination->flow_target_time_s = source.flow.target_time_s;
    destination->flow_target_g_s = source.flow.target_g_s;
    destination->flow_observed_g_s = source.flow.observed_flow_g_s;
    destination->flow_predicted_g_s = source.flow.predicted_flow_g_s;
    destination->flow_target_drive_percent = source.flow.target_drive_percent;
    destination->flow_effective_percent =
        static_cast<float>(source.desired_percent);
    destination->flow_settings = source.flow_settings;
    destination->flow_shot_settings = source.shot_active ?
        source.flow.settings : source.flow_settings;
    destination->preinfusion_enabled = source.preinfusion.enabled;
    destination->preinfusion_phase = source.preinfusion.phase;
    destination->preinfusion_failure_reason =
        source.preinfusion.failure_reason;
    destination->preinfusion_stop_request_failed =
        source.preinfusion.stop_request_failed;
    destination->preinfusion_start_percent =
        source.preinfusion.start_percent;
    destination->preinfusion_target_pressure_mbar =
        source.preinfusion.target_pressure_mbar;
    destination->preinfusion_acquisition_deadline_us =
        source.preinfusion.acquisition_deadline_us;
    destination->bloom_start_us = source.preinfusion.bloom_start_us;
    destination->bloom_end_us = source.preinfusion.bloom_end_us;
    destination->normal_brew_start_us =
        source.preinfusion.normal_brew_start_us;
    destination->startup_calibration_state =
        source.startup_calibration_state;
    destination->startup_calibration_valid =
        source.startup_calibration_valid;
    destination->startup_calibration_frequency_valid =
        source.startup_calibration_frequency_valid;
    destination->startup_calibration_frequency_hz =
        source.startup_calibration_frequency_hz;
    destination->startup_calibration_get_valid =
        source.startup_calibration_get_valid;
    destination->startup_calibration_get_percent =
        source.startup_calibration_get_percent;
    coffee_text_copy(destination->startup_calibration_error,
        sizeof(destination->startup_calibration_error), source.startup_calibration_error);
    memcpy(destination->selected_recipe_id, source.selected_recipe_id,
           sizeof(destination->selected_recipe_id));
    memcpy(destination->pending_recipe_id, source.pending_recipe_id,
           sizeof(destination->pending_recipe_id));
    memcpy(destination->shot_id, source.shot_id,
           sizeof(destination->shot_id));
    coffee_text_copy(destination->error, sizeof(destination->error), source.error);
}

void pump_strength_notify_worker() {
    TaskHandle_t task = nullptr;
    portENTER_CRITICAL(&s_lock);
    task = s_pump_strength_task;
    portEXIT_CRITICAL(&s_lock);
    if (task != nullptr) xTaskNotifyGive(task);
}

bool s_started = false;
char s_data_plane_start_error[144] = {};
coffee_data_plane_status_t s_status = {};
coffee_capture_storage_failure_t s_first_capture_failure = {};
coffee_shot_store_storage_failure_t s_first_shot_store_failure = {};
coffee_machine_snapshot_t s_snapshot = {};
uint64_t s_machine_powered_at_us = 0;
SemaphoreHandle_t s_brew_asset_mutex = nullptr;
FILE *s_brew_asset_file = nullptr;
bool s_brew_asset_active = false;
uint32_t s_brew_asset_token = 0;
uint32_t s_brew_asset_size = 0;
uint32_t s_brew_asset_received = 0;
char s_brew_asset_sha256[65] = {};
// Bulk event records live in PSRAM; s_lock remains internal for synchronization.
coffee_machine_event_ring_t *s_machine_event_ring = nullptr;
coffee_touch_event_ring_t s_touch_event_ring = {};
uint64_t s_last_uart_activity_us = 0;
float s_target_c = 94.0f;
float s_steam_target_c = 140.0f;
bool s_target_profile_configured = false;
char s_runtime_id[65] = {};
char s_profile_revision[65] = {};
char s_firmware_revision[128] = {};
char s_transport_revision[48] = {};
uint32_t s_next_job_id = 1;
uint8_t s_next_job_slot = 0;
coffee_data_job_slot_t s_jobs[kJobSlots] = {};
coffee_ota_upload_status_t s_ota_upload = {};
uint32_t s_ota_begin_job_id = 0;
// Serializes noncreating restore probes with OTA begin admission.
bool s_ota_restore_or_begin_pending = false;
FILE *s_ota_upload_file = nullptr;
char s_ota_upload_temp_path[160] = {};
mbedtls_sha256_context s_ota_upload_hash = {};
coffee_ota_release_scanner_t s_ota_upload_release_scanner = {};
bool s_ota_upload_integrity_active = false;
coffee_ota_record_t s_ota_record = {};
bool s_have_ota_record = false;
uint8_t s_ota_journal_slot = 0;
coffee_usb_ota_poc_record_t s_usb_ota_poc_record = {};
coffee_usb_ota_poc_lookup_t s_usb_ota_poc_lookup =
    COFFEE_USB_OTA_POC_LOOKUP_ERROR;
coffee_usb_ota_poc_record_t s_usb_ota_poc_status_record = {};
coffee_usb_ota_poc_lookup_t s_usb_ota_poc_status_lookup =
    COFFEE_USB_OTA_POC_LOOKUP_ERROR;
coffee_usb_ota_poc_diagnostics_t s_usb_ota_poc_diagnostics = {};
bool s_usb_ota_poc_operation_pending = false;
bool s_usb_ota_poc_storage_active = false;
uint8_t *s_usb_ota_poc_receive_buffer = nullptr;
uint32_t s_usb_ota_poc_receive_lease = 0;
uint32_t s_usb_ota_poc_next_lease = 1;
uint32_t s_usb_ota_poc_inflight_job_id = 0;
uint8_t s_usb_ota_poc_inflight_job_state = 0;
bool s_usb_ota_poc_receive_begin_pending = false;
bool s_usb_ota_poc_receive_active = false;
bool s_usb_ota_poc_receive_failed = false;
bool s_usb_ota_poc_http_receive = false;
bool s_usb_ota_poc_receive_hash_active = false;
FILE *s_usb_ota_poc_receive_file = nullptr;
coffee_usb_ota_poc_upload_t s_usb_ota_poc_upload = {};
uint32_t s_usb_ota_poc_received_bytes = 0;
uint32_t s_usb_ota_poc_http_durable_bytes = 0;
uint8_t s_usb_ota_poc_target_slot = 0;
uint64_t s_usb_ota_poc_write_total_us = 0;
uint64_t s_usb_ota_poc_fwrite_us = 0;
uint64_t s_usb_ota_poc_sha_update_us = 0;
uint64_t s_usb_ota_poc_storage_wait_us = 0;
uint64_t s_usb_ota_poc_finish_us = 0;
uint64_t s_usb_ota_poc_sync_us = 0;
uint64_t s_usb_ota_poc_phase_started_us = 0;
uint64_t s_usb_ota_poc_block_started_us = 0;
uint64_t s_usb_ota_poc_wait_started_us = 0;
uint64_t s_usb_ota_poc_finish_started_us = 0;
coffee_usb_ota_poc_receive_stats_t s_usb_ota_poc_last_receive_stats = {};
mbedtls_sha256_context s_usb_ota_poc_receive_hash = {};
// Confirmation runs on the storage owner; keep its bounded report off that
// task's stack and copy it into the public job/status records before reuse.
coffee_ota_journal_load_result_t s_ota_confirmation_journal_diagnostic = {};
char s_ota_confirmation_error[96] = {};

uint64_t now_us() {
    return static_cast<uint64_t>(esp_timer_get_time());
}

/*
 * These owner units stay in this translation unit to preserve the existing
 * s_lock, shared snapshots, task order, and storage/OTA transaction spans.
 */
#include "data_plane_display_helpers.inc.hpp"
#include "data_plane_storage_state.inc.hpp"
#include "data_plane_display_state_helpers.inc.hpp"
#include "data_plane_shot_state.inc.hpp"
#include "data_plane_storage_queues.inc.hpp"
#include "data_plane_storage_failures.inc.hpp"
#include "data_plane_job_state.inc.hpp"
#include "data_plane_ota_state.inc.hpp"
#include "data_plane_log_catalog.inc.hpp"
#include "data_plane_shot_store_init.inc.hpp"
#include "data_plane_shot_loss_storage.inc.hpp"
#include "data_plane_temperature_learning_storage.inc.hpp"
#include "data_plane_shot_store_events.inc.hpp"
#include "data_plane_flow_debug_storage.inc.hpp"
#include "data_plane_shot_request.inc.hpp"
#include "data_plane_log_request.inc.hpp"

#include "data_plane_ota_processing.inc.hpp"

constexpr uint8_t kStorageWorkHadRecord = 1U;
constexpr uint8_t kStorageWorkDidOperation = 2U;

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

#include "data_plane_brew_owner.inc.hpp"

#include "data_plane_display_owner.inc.hpp"

#include "data_plane_display_api.inc.hpp"

extern "C" bool coffee_data_plane_start(void) {
    portENTER_CRITICAL(&s_lock);
    const bool startup_attempt = !s_started;
    portEXIT_CRITICAL(&s_lock);
    if (startup_attempt) coffee_startup_diagnostics_begin();
    portENTER_CRITICAL(&s_lock);
    s_data_plane_start_error[0] = '\0';
    if (!s_pump_strength_initialized) {
        coffee_pump_strength_init(&s_pump_strength);
        coffee_pump_flow_learning_state_default(
            &s_pump_strength.flow_settings, &s_pump_flow_learning_state);
        memset(&s_pump_link_status, 0, sizeof(s_pump_link_status));
        s_pump_link_status.selected_interface_mode =
            COFFEE_PUMP_INTERFACE_UART;
        s_pump_strength_initialized = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (s_display_capture_mutex == nullptr) {
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "display_capture_mutex_enter", "main", "enter", nullptr);
        }
        const InternalHeapSample before = internal_heap_sample();
        s_display_capture_mutex = xSemaphoreCreateMutex();
        if (s_display_capture_mutex == nullptr) {
            record_data_plane_start_allocation_failure(
                "display capture mutex", before, internal_heap_sample());
            return false;
        }
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "display_capture_mutex_ready", "main", "ok", nullptr);
        }
    }
    // Display editing is optional: failed PSRAM allocation is reported in
    // status, while telemetry, UART, storage, and other workers still start.
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "display_ui_storage_enter", "main", "enter", nullptr);
    }
    const bool display_ui_storage_ready = display_ui_storage_initialize();
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "display_ui_storage_returned", "main",
            display_ui_storage_ready ? "ok" : "degraded",
            display_ui_storage_ready ? nullptr : "display UI storage unavailable");
    }
    if (s_display_ui_mutex == nullptr) {
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "display_ui_mutex_enter", "main", "enter", nullptr);
        }
        s_display_ui_mutex = xSemaphoreCreateMutex();
        if (s_display_ui_mutex == nullptr) {
            portENTER_CRITICAL(&s_lock);
            ++s_status.display_ui_errors;
            portEXIT_CRITICAL(&s_lock);
            if (startup_attempt) {
                coffee_startup_diagnostics_checkpoint(
                    "display_ui_mutex_returned", "main", "degraded",
                    "display UI mutex unavailable");
            }
        } else if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "display_ui_mutex_returned", "main", "ok", nullptr);
        }
    }
    portENTER_CRITICAL(&s_lock);
    bool already_started = s_started;
    portEXIT_CRITICAL(&s_lock);
    if (already_started) {
        return true;
    }
    if (!coffee_data_plane_control_owner_wake_init()) return false;
    if (s_machine_event_ring == nullptr) {
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "machine_event_ring_enter", "main", "enter", nullptr);
        }
        const InternalHeapSample before = internal_heap_sample();
        s_machine_event_ring = static_cast<coffee_machine_event_ring_t *>(
            heap_caps_calloc(1, sizeof(coffee_machine_event_ring_t),
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (s_machine_event_ring == nullptr) {
            record_data_plane_start_allocation_failure(
                "machine event PSRAM ring", before, internal_heap_sample());
            return false;
        }
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "machine_event_ring_ready", "main", "ok", nullptr);
        }
    }
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "target_fallback_read_enter", "main", "enter", nullptr);
        const char *target_source = load_target_from_nvs();
        coffee_startup_diagnostics_checkpoint(
            "target_fallback_read_returned", "main", target_source, nullptr);
    }
    if (display_capture_take(portMAX_DELAY)) {
        s_display_capture_available = false;
        s_display_has_presented = false;
        s_display_presented_generation = 0;
        s_display_presented_at_us = 0;
        xSemaphoreGive(s_display_capture_mutex);
    }
    InternalHeapSample queue_before[5] = {};
    InternalHeapSample queue_after[5] = {};
    QueueHandle_t telemetry = nullptr;
    QueueHandle_t shot_events = nullptr;
    QueueHandle_t shot_jobs = nullptr;
    QueueHandle_t logs = nullptr;
    QueueHandle_t ota = nullptr;
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "startup_queues_enter", "main", "enter", nullptr);
    }
    queue_before[0] = internal_heap_sample();
    const char *telemetry_failure_stage = nullptr;
    telemetry = create_telemetry_queue(&telemetry_failure_stage);
    queue_after[0] = internal_heap_sample();
    queue_before[1] = internal_heap_sample();
    const char *shot_failure_stage = nullptr;
    shot_events = create_shot_event_queue(&shot_failure_stage);
    queue_after[1] = internal_heap_sample();
    queue_before[2] = internal_heap_sample();
    shot_jobs = create_shot_job_queue();
    queue_after[2] = internal_heap_sample();
    queue_before[3] = internal_heap_sample();
    logs = xQueueCreate(kLogRequestQueueDepth, sizeof(LogRequest));
    queue_after[3] = internal_heap_sample();
    queue_before[4] = internal_heap_sample();
    ota = xQueueCreate(kOtaQueueDepth, sizeof(OtaCommand));
    queue_after[4] = internal_heap_sample();
    if (telemetry == nullptr || shot_events == nullptr || shot_jobs == nullptr ||
        logs == nullptr || ota == nullptr) {
        const size_t failed_queue = telemetry == nullptr ? 0U :
            shot_events == nullptr ? 1U : shot_jobs == nullptr ? 2U :
            logs == nullptr ? 3U : 4U;
        static const char *const queue_stages[] = {
            "telemetry queue", "shot recording queue", "shot job queue",
            "storage log queue", "OTA queue",
        };
        const char *failed_stage = failed_queue == 0U &&
                telemetry_failure_stage != nullptr ? telemetry_failure_stage :
            failed_queue == 1U && shot_failure_stage != nullptr ?
                shot_failure_stage :
            queue_stages[failed_queue];
        record_data_plane_start_allocation_failure(
            failed_stage, queue_before[failed_queue],
            queue_after[failed_queue]);
        if (telemetry != nullptr) delete_telemetry_queue(telemetry);
        if (shot_events != nullptr) delete_shot_event_queue(shot_events);
        if (shot_jobs != nullptr) delete_shot_job_queue(shot_jobs);
        if (logs != nullptr) vQueueDelete(logs);
        if (ota != nullptr) vQueueDelete(ota);
        return false;
    }
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "startup_queues_ready", "main", "ok", nullptr);
    }
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "shot_query_buffers_enter", "main", "enter", nullptr);
    }
    InternalHeapSample result_before = internal_heap_sample();
    ShotQueryResult *shot_result = static_cast<ShotQueryResult *>(
        heap_caps_calloc(1, sizeof(ShotQueryResult),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    char *shot_json = static_cast<char *>(heap_caps_malloc(
        kShotJobJsonBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (shot_result == nullptr || shot_json == nullptr) {
        if (shot_result != nullptr) heap_caps_free(shot_result);
        if (shot_json != nullptr) heap_caps_free(shot_json);
        record_data_plane_start_allocation_failure(
            "shot query PSRAM buffers", result_before, internal_heap_sample());
        delete_telemetry_queue(telemetry);
        delete_shot_event_queue(shot_events);
        delete_shot_job_queue(shot_jobs);
        vQueueDelete(logs);
        vQueueDelete(ota);
        return false;
    }
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "shot_query_buffers_ready", "main", "ok", nullptr);
    }
    const InternalHeapSample brew_decision_before = internal_heap_sample();
    if (!create_brew_pump_decision_scratch()) {
        record_data_plane_start_allocation_failure(
            "brew pump decision scratch PSRAM", brew_decision_before,
            internal_heap_sample());
        heap_caps_free(shot_result);
        heap_caps_free(shot_json);
        delete_telemetry_queue(telemetry);
        delete_shot_event_queue(shot_events);
        delete_shot_job_queue(shot_jobs);
        vQueueDelete(logs);
        vQueueDelete(ota);
        return false;
    }
    const InternalHeapSample telemetry_before = internal_heap_sample();
    TelemetryState *telemetry_state = create_telemetry_state();
    if (telemetry_state == nullptr) {
        record_data_plane_start_allocation_failure(
            "telemetry state PSRAM", telemetry_before,
            internal_heap_sample());
        destroy_brew_pump_decision_scratch();
        heap_caps_free(shot_result);
        heap_caps_free(shot_json);
        delete_telemetry_queue(telemetry);
        delete_shot_event_queue(shot_events);
        delete_shot_job_queue(shot_jobs);
        vQueueDelete(logs);
        vQueueDelete(ota);
        return false;
    }
    s_shot_query_result = shot_result;
    s_shot_job_json = shot_json;
    s_telemetry_queue = telemetry;
    s_shot_event_queue = shot_events;
    s_shot_job_queue = shot_jobs;
    s_log_queue = logs;
    s_ota_queue = ota;
    portENTER_CRITICAL(&s_lock);
    s_snapshot.temperature_c = NAN;
    s_snapshot.sensor_temperature_c = NAN;
    s_brew_observations.reset_brew_input_locked();
    s_machine_powered_at_us = 0;
    s_snapshot.target_temperature_c = s_target_c;
    s_snapshot.steam_target_temperature_c = s_steam_target_c;
    s_snapshot.effective_target_temperature_c = s_target_c;
    s_snapshot.display_offset_c = 10.0f;
    s_snapshot.sample_age_ms = UINT32_MAX;
    s_pump_startup_telemetry_safe = false;
    s_snapshot.steam_mode = false;
    s_snapshot.steam_mode_known = true;
    s_snapshot.steam_mode_source = COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW;
    memset(&s_selected_recipe, 0, sizeof(s_selected_recipe));
    s_selected_recipe_program.version = 0;
    s_live_recipe_program.version = 0;
    s_native_request_recipe_program.version = 0;
    memset(&s_live_recipe, 0, sizeof(s_live_recipe));
    s_live_recipe_valid = false;
    coffee_text_copy(s_selected_recipe.id, sizeof(s_selected_recipe.id), "unspecified");
    coffee_text_copy(s_selected_recipe.name, sizeof(s_selected_recipe.name),
        "Unspecified");
    s_selected_recipe.revision = 1;
    s_selected_recipe.pump_strength_percent =
        COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    s_selected_recipe.is_unspecified = 1;
    (void)coffee_pump_strength_select_recipe(&s_pump_strength,
        s_selected_recipe.id, s_selected_recipe.revision,
        s_selected_recipe.pump_strength_percent);
    s_status.shot_store_state = 0;
    coffee_text_copy(s_status.shot_store_error, sizeof(s_status.shot_store_error),
        "starting");
    s_status.shot_queue_depth = 0;
    s_status.shot_queue_high_water = 0;
    s_status.shot_queue_dropped = 0;
    s_status.shot_queue_capacity = kShotEventQueueDepth;
    s_status.shot_queue_last_drop_event = 0;
    s_status.shot_queue_last_drop_us = 0;
    s_shot_admission_dropped = 0;
    s_status.shot_admission_dropped = 0;
    s_status.shot_loss_generation = 0;
    s_display_task_ready = false;
    s_touch_task_ready = false;
    s_display_button_wake_pending = false;
    s_display_ui_wake_pending = false;
    s_display_ui_wake_deadline_us = 0;
    coffee_touch_event_ring_init(&s_touch_event_ring);
    s_status.touch_input_available = 0;
    s_status.touch_events_overwritten = 0;
    s_last_uart_activity_us = now_us();
    portEXIT_CRITICAL(&s_lock);
    InternalHeapSample task_before = internal_heap_sample();
    InternalHeapSample task_after = {};
    const char *failed_worker = nullptr;
    bool telemetry_task_started = false;
    // Resource-history admission is optional and bounded. Failure degrades
    // diagnostics only; it must not prevent UART/control startup.
    create_resource_history_queues();
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "storage_task_create_enter", "main", "enter", nullptr);
    }
    // Bulk persistence yields to telemetry, pump UART, and display workers.
    BaseType_t created = xTaskCreate(storage_task, "coffee_storage",
                                     kStorageTaskStackBytes, nullptr,
                                     tskIDLE_PRIORITY + 1, &s_storage_task);
    task_after = internal_heap_sample();
    if (created != pdPASS) failed_worker = "storage task";
    if (startup_attempt && created == pdPASS) {
        coffee_startup_diagnostics_checkpoint(
            "storage_task_created", "main", "ok", nullptr);
    }
    if (created == pdPASS) {
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "telemetry_task_create_enter", "main", "enter", nullptr);
        }
        task_before = internal_heap_sample();
        // Keep the capture consumer ahead of bulk storage work.
        created = xTaskCreate(telemetry_task, "coffee_telemetry", 4096,
                              telemetry_state,
                              tskIDLE_PRIORITY + 5, &s_telemetry_task);
        task_after = internal_heap_sample();
        if (created != pdPASS) failed_worker = "telemetry task";
        if (startup_attempt && created == pdPASS) {
            coffee_startup_diagnostics_checkpoint(
                "telemetry_task_created", "main", "ok", nullptr);
        }
        telemetry_task_started = created == pdPASS;
    }
    if (created == pdPASS) {
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "touch_task_create_enter", "main", "enter", nullptr);
        }
        task_before = internal_heap_sample();
        const BaseType_t touch_created = xTaskCreate(
            touch_task, "coffee_touch", 3072, nullptr,
            tskIDLE_PRIORITY + 2, &s_touch_task);
        task_after = internal_heap_sample();
        portENTER_CRITICAL(&s_lock);
        s_touch_task_ready = touch_created == pdPASS;
        s_status.touch_input_available = s_touch_task_ready ? 1U : 0U;
        portEXIT_CRITICAL(&s_lock);
        coffee_data_plane_control_owner_wake_ui();
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "touch_task_create_returned", "main",
                touch_created == pdPASS ? "ok" : "degraded",
                touch_created == pdPASS ? nullptr : "touch task unavailable");
        }
    }
    if (created == pdPASS) {
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "display_task_create_enter", "main", "enter", nullptr);
        }
        task_before = internal_heap_sample();
        created = xTaskCreate(display_task, "coffee_display", 4096, nullptr,
                              tskIDLE_PRIORITY + 2, &s_display_task);
        task_after = internal_heap_sample();
        if (created != pdPASS) failed_worker = "display task";
        if (startup_attempt && created == pdPASS) {
            coffee_startup_diagnostics_checkpoint(
                "display_task_created", "main", "ok", nullptr);
        }
    }
    if (created != pdPASS) {
        record_data_plane_start_allocation_failure(
            failed_worker == nullptr ? "unknown worker" : failed_worker,
            task_before, task_after);
        status_error(s_data_plane_start_error);
        if (s_storage_task == nullptr) delete_resource_history_queues();
        if (!telemetry_task_started) {
            destroy_brew_pump_decision_scratch();
            destroy_telemetry_state(telemetry_state);
        }
        return false;
    }
    if (s_pump_strength_task == nullptr) {
        TaskHandle_t pump_task = nullptr;
        const BaseType_t pump_created = xTaskCreate(
            pump_strength_task, "coffee_pump_strength",
            kPumpStrengthTaskStackBytes, nullptr, tskIDLE_PRIORITY + 2,
            &pump_task);
        bool pump_work_pending = false;
        portENTER_CRITICAL(&s_lock);
        if (pump_created == pdPASS) {
            s_pump_strength_task = pump_task;
            pump_work_pending = s_pump_strength.shot_active ||
                                s_pump_strength.reset_once ||
                                s_pump_startup_telemetry_safe;
        } else {
            coffee_pump_strength_worker_available(&s_pump_strength, false,
                                                  "task_create");
        }
        portEXIT_CRITICAL(&s_lock);
        if (pump_created == pdPASS && pump_work_pending)
            xTaskNotifyGive(pump_task);
    }
    portENTER_CRITICAL(&s_lock);
    s_started = true;
    s_status.storage_state = 0;
    portEXIT_CRITICAL(&s_lock);
    if (startup_attempt) coffee_startup_diagnostics_started();
    return true;
}

extern "C" bool coffee_data_plane_control_owner_wake_init(void) {
    if (s_control_owner_wakeup != nullptr) return true;
    s_control_owner_wakeup = xSemaphoreCreateBinaryStatic(
        &s_control_owner_wakeup_storage);
    return s_control_owner_wakeup != nullptr;
}

extern "C" void coffee_data_plane_control_owner_wake(void) {
    if (s_control_owner_wakeup == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    s_control_owner_wake_reasons |= COFFEE_CONTROL_OWNER_WAKE_CONTROL;
    portEXIT_CRITICAL(&s_lock);
    (void)xSemaphoreGive(s_control_owner_wakeup);
}

extern "C" void coffee_data_plane_control_owner_wake_ui(void) {
    if (s_control_owner_wakeup == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    s_control_owner_wake_reasons |= COFFEE_CONTROL_OWNER_WAKE_UI;
    portEXIT_CRITICAL(&s_lock);
    (void)xSemaphoreGive(s_control_owner_wakeup);
}

extern "C" void coffee_data_plane_control_owner_wake_for_scale(void) {
    portENTER_CRITICAL(&s_lock);
    const bool shot_active =
        s_brew_observations.shot_active_for_scale_locked(s_status);
    portEXIT_CRITICAL(&s_lock);
    if (shot_active)
        coffee_data_plane_control_owner_wake();
}

extern "C" uint32_t coffee_data_plane_control_owner_wait(int32_t timeout_ms) {
    if (s_control_owner_wakeup == nullptr) return 0;
    TickType_t timeout = portMAX_DELAY;
    if (timeout_ms >= 0) {
        timeout = pdMS_TO_TICKS((uint32_t)timeout_ms);
        if (timeout_ms > 0 && timeout == 0) timeout = 1;
    }
    (void)xSemaphoreTake(s_control_owner_wakeup, timeout);
    portENTER_CRITICAL(&s_lock);
    const uint32_t wake_reasons = s_control_owner_wake_reasons;
    s_control_owner_wake_reasons = 0;
    portEXIT_CRITICAL(&s_lock);
    return wake_reasons;
}

extern "C" void coffee_data_plane_startup_confirmed(void) {
    coffee_startup_diagnostics_confirmed();
}

extern "C" void coffee_data_plane_sound_settings_set(uint8_t volume,
                                                      bool muted) {
    portENTER_CRITICAL(&s_lock);
    s_sound_volume = volume;
    s_sound_muted = muted;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_sound_settings_get(uint8_t *volume,
                                                      bool *muted) {
    if (volume == nullptr && muted == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    if (volume != nullptr) *volume = s_sound_volume;
    if (muted != nullptr) *muted = s_sound_muted;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_display_sleep_settings_set(
    bool enabled, bool scheduled, uint16_t start_minute, uint16_t end_minute) {
    portENTER_CRITICAL(&s_lock);
    s_display_sleep_settings = {enabled, scheduled, start_minute, end_minute};
    portEXIT_CRITICAL(&s_lock);
}

#include "data_plane_identity_api.inc.hpp"

#include "data_plane_brew_api.inc.hpp"

#include "data_plane_brew_asset_api.inc.hpp"


#include "data_plane_display_capture_api.inc.hpp"

#include "data_plane_storage_status_api.inc.hpp"

#include "data_plane_target_api.inc.hpp"

#include "data_plane_shot_storage_api.inc.hpp"

#include "data_plane_pump_flow_api.inc.hpp"

#include "data_plane_ota_api.inc.hpp"

#include "data_plane_flow_debug.inc.hpp"
