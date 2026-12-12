#ifndef COFFEE_DATA_PLANE_H
#define COFFEE_DATA_PLANE_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "transport_core.h"
#include "shot_store.h"
#include "temperature_learning.h"
#include "touch_event_ring.h"
#include "usb_ota_poc.h"
#include "display_ui_contract.h"
#include "pump_strength_status.h"
#include "pump_flow_debug.h"
#include "pressure_sensor.h"
#include "display_geometry.h"
#include "display_graph_layout.h"

#define COFFEE_LOG_CAPTURE_MAX_FILES 16
#define COFFEE_LOG_RESOURCE_MAX_FILES 2
#define COFFEE_LOG_MAX_FILES \
    (COFFEE_LOG_CAPTURE_MAX_FILES + COFFEE_LOG_RESOURCE_MAX_FILES)
#define COFFEE_LOG_NAME_BYTES 48
#define COFFEE_LOG_PAGE_MAX 4096
#define COFFEE_SHOT_JOB_RESULT_MAX (32U * 1024U)
#define COFFEE_GRAPH_POINTS 60
#define COFFEE_OTA_ID_BYTES 65
#define COFFEE_DISPLAY_CAPTURE_ID_BYTES 33
#define COFFEE_DISPLAY_CAPTURE_READ_MAX 4096
#define COFFEE_SOUND_DEFAULT_VOLUME 80U
#define COFFEE_DISPLAY_CAPTURE_WIDTH COFFEE_DISPLAY_LANDSCAPE_WIDTH
#define COFFEE_DISPLAY_CAPTURE_HEIGHT COFFEE_DISPLAY_LANDSCAPE_HEIGHT
#define COFFEE_DISPLAY_CAPTURE_STRIDE (COFFEE_DISPLAY_CAPTURE_WIDTH * 3U)
#define COFFEE_DISPLAY_CAPTURE_BYTES COFFEE_DISPLAY_MAX_CAPTURE_BYTES
#define COFFEE_DISPLAY_UI_MAX_COMMANDS 320
#define COFFEE_DISPLAY_UI_GRAPH_BINS 76
#define COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES \
    (COFFEE_DISPLAY_UI_GRAPH_BINS * 4)

typedef struct {
    uint8_t trace[COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES];
    uint8_t pump_trace[COFFEE_DISPLAY_UI_GRAPH_BINS];
    uint8_t pressure_trace[COFFEE_DISPLAY_UI_GRAPH_BINS];
    uint8_t weight_trace[COFFEE_DISPLAY_UI_GRAPH_BINS]; // half grams, 254 unobserved, 255 gap
    uint8_t inlet_trace[COFFEE_DISPLAY_UI_GRAPH_BINS]; // estimated inlet flow in tenths of mL/s
    uint8_t target_pressure_trace[COFFEE_DISPLAY_UI_GRAPH_BINS];
} coffee_display_ui_graph_t;

typedef enum {
    COFFEE_DISPLAY_UI_FILL_SCREEN = 1,
    COFFEE_DISPLAY_UI_TEXT_WRAP = 2,
    COFFEE_DISPLAY_UI_TEXT_COLOR = 3,
    COFFEE_DISPLAY_UI_FONT = 4,
    COFFEE_DISPLAY_UI_TEXT_SIZE = 5,
    COFFEE_DISPLAY_UI_TEXT = 6,
    COFFEE_DISPLAY_UI_TEXT_RIGHT = 7,
    COFFEE_DISPLAY_UI_LINE = 8,
    COFFEE_DISPLAY_UI_CIRCLE = 9,
    COFFEE_DISPLAY_UI_FILL_CIRCLE = 10,
    COFFEE_DISPLAY_UI_ARC = 11,
    COFFEE_DISPLAY_UI_TASK_GRAPH = 12,
    COFFEE_DISPLAY_UI_WHEN = 13,
    COFFEE_DISPLAY_UI_END_WHEN = 14,
    COFFEE_DISPLAY_UI_READY_GRAPH = 15,
    COFFEE_DISPLAY_UI_LIVE_GRAPH = 16,
    COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH = 17,
    COFFEE_DISPLAY_UI_PLAN = 18,
    COFFEE_DISPLAY_UI_STATISTICS = 19
} coffee_display_ui_opcode_t;

typedef enum {
    COFFEE_DISPLAY_UI_FONT_FONT0 = 0,
    COFFEE_DISPLAY_UI_FONT_DEJAVU9 = 1,
    COFFEE_DISPLAY_UI_FONT_DEJAVU12 = 2,
    COFFEE_DISPLAY_UI_FONT_DEJAVU18 = 3,
    COFFEE_DISPLAY_UI_FONT_DEJAVU40 = 4
} coffee_display_ui_font_t;

typedef union {
    char text[COFFEE_DISPLAY_UI_TEXT_BYTES];
    int16_t graph_args[8];
} coffee_display_ui_payload_t;

typedef struct {
    uint8_t opcode;
    uint8_t font;
    uint16_t color;
    uint16_t background_color;
    uint8_t binding;
    uint8_t reserved;
    uint16_t alternate_color;
    int16_t args[6];
    coffee_display_ui_payload_t payload;
} coffee_display_ui_command_t;

/* Public sources for inferred steam mode used by display and native control. */
#define COFFEE_STEAM_MODE_SOURCE_UNKNOWN 0
#define COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW 1
#define COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE 2
#define COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT 3

typedef enum {
    COFFEE_MACHINE_TIMER_OFF = 0,
    COFFEE_MACHINE_TIMER_WARMING = 1,
    COFFEE_MACHINE_TIMER_READY = 2,
    COFFEE_MACHINE_TIMER_SHOT = 3,
    COFFEE_MACHINE_TIMER_LAST_SHOT = 4,
    COFFEE_MACHINE_TIMER_CLEANING = 5,
    COFFEE_MACHINE_TIMER_COOLING = 6,
} coffee_machine_timer_state_t;

static inline coffee_machine_timer_state_t coffee_machine_temperature_state(
        float temperature_c, float target_c) {
    const float tolerance_c = 2.0f;
    if (!isfinite(temperature_c) || !isfinite(target_c))
        return COFFEE_MACHINE_TIMER_OFF;
    if (temperature_c < target_c - tolerance_c) return COFFEE_MACHINE_TIMER_WARMING;
    if (temperature_c > target_c + tolerance_c) return COFFEE_MACHINE_TIMER_COOLING;
    return COFFEE_MACHINE_TIMER_READY;
}

static inline const char *coffee_machine_temperature_label(uint8_t state) {
    switch (state) {
        case COFFEE_MACHINE_TIMER_WARMING: return "PREHEATING";
        case COFFEE_MACHINE_TIMER_COOLING: return "COOLING DOWN";
        case COFFEE_MACHINE_TIMER_READY: return "READY";
        default: return "";
    }
}

typedef struct {
    uint64_t brew_rise_us;
    uint64_t hot_water_rise_us;
    uint64_t lamps_on_since_us;
    uint64_t last_original_lcc_rx_us;
    uint32_t last_capture_sequence;
    uint16_t flushes_completed;
    uint8_t active;
    uint8_t preserve_previous_tail;
    uint8_t hot_water_level_known;
    uint8_t hot_water_pressed;
    uint8_t pump_level_known;
    uint8_t previous_pump_on;
    uint8_t flush_count_uncertain;
    uint8_t original_lcc_buffer[10];
    uint8_t original_lcc_length;
} coffee_cleaning_state_t;


typedef struct {
    float temperature_c;
    float sensor_temperature_c;
    // The configured brew target remains independent from the active mode.
    float target_temperature_c;
    float steam_target_temperature_c;
    float effective_target_temperature_c;
    float display_offset_c;
    uint32_t sample_age_ms;
    uint32_t lcc_bytes;
    uint32_t gicar_bytes;
    uint32_t sequence;
    uint32_t shot_history_revision;
    uint64_t sample_rx_us;
    uint64_t monotonic_us;
    int16_t heater_percent;
    uint16_t heater_samples;
    // Button/pump inference, not an independently read stock LCC mode/setpoint.
    bool steam_mode;
    bool steam_mode_known;
    uint64_t steam_mode_on_us;
    uint8_t steam_mode_source;
    uint8_t timer_state;
    uint32_t timer_seconds;
    uint16_t cleaning_flush_count;
    uint8_t cleaning_flush_count_uncertain;
    uint8_t graph_count;
    uint32_t graph_epoch;
    uint64_t graph_sequence;
    uint64_t graph_head_us;
    int16_t graph_tenths[COFFEE_GRAPH_POINTS];
    int16_t heater_graph_percent[COFFEE_GRAPH_POINTS];
    uint64_t graph_timestamps_us[COFFEE_GRAPH_POINTS];
    uint8_t display_rotation;
    uint8_t display_rotation_requested;
    uint16_t display_width;
    uint16_t display_height;
    uint32_t display_geometry_generation;
    uint8_t display_rotation_pending;
    uint8_t display_rotation_error;
} coffee_machine_snapshot_t;

enum {
    COFFEE_BREW_GESTURE_NONE = 0,
    COFFEE_BREW_GESTURE_PENDING,
    COFFEE_BREW_GESTURE_TAP,
    COFFEE_BREW_GESTURE_FLUSH,
};
#define COFFEE_BREW_GESTURE_WINDOW_US 1000000ULL

/* Decoder-owned signal snapshot consumed directly by native control owners. */
typedef struct {
    uint64_t now_us;
    uint64_t last_gicar_rx_us;
    uint64_t last_lcc_rx_us;
    uint64_t sensor_rx_us;
    uint64_t brew_button_rx_us;
    uint64_t brew_rise_rx_us;
    uint64_t brew_gesture_rx_us;
    uint64_t steam_button_rx_us;
    uint64_t hot_water_button_rx_us;
    uint64_t pump_rx_us;
    uint64_t valve_rx_us;
    float sensor_temperature_c;
    uint32_t telemetry_gap_generation;
    uint32_t machine_event_sequence;
    uint32_t machine_event_lost;
    uint8_t steam_mode_known;
    uint8_t steam_mode;
    uint8_t gicar_known;
    uint8_t brew_button;
    uint8_t steam_button;
    uint8_t hot_water_button;
    uint8_t lcc_known;
    uint8_t original_lcc_known;
    uint8_t original_pump;
    uint8_t original_valve;
    uint8_t pump;
    uint8_t valve;
    uint8_t heater_actual_valid;
    uint8_t reported_output_flow_valid;
    uint8_t pump_model_flow_valid;
    uint8_t brew_gesture;
    uint64_t original_lcc_rx_us;
    uint8_t timer_state;
    uint8_t timer_known;
    char cleaning_shot_id[COFFEE_SHOT_ID_BYTES];
    /* Fresh telemetry inputs for the native thermal owner. */
    uint64_t heater_actual_rx_us;
    uint64_t reported_output_flow_rx_us;
    uint64_t pump_model_flow_rx_us;
    int32_t reported_output_flow_cg_s;
    int32_t pump_model_flow_milli_g_s;
    uint16_t heater_actual_permille;
} coffee_brew_input_t;

/* Observe the original Brew level after the cleaning chord has been resolved. */
static inline void coffee_brew_gesture_observe(coffee_brew_input_t *input,
    bool pressed, bool rise, bool eligible, uint64_t at_us) {
    if (!eligible || rise) {
        input->brew_gesture = eligible ? COFFEE_BREW_GESTURE_PENDING :
            COFFEE_BREW_GESTURE_NONE;
        input->brew_gesture_rx_us = 0;
        return;
    }
    if (input->brew_gesture == COFFEE_BREW_GESTURE_FLUSH && !pressed) {
        input->brew_gesture = COFFEE_BREW_GESTURE_NONE;
        input->brew_gesture_rx_us = 0;
        return;
    }
    if (input->brew_gesture != COFFEE_BREW_GESTURE_PENDING ||
        at_us <= input->brew_rise_rx_us) return;
    const uint64_t held_us = at_us - input->brew_rise_rx_us;
    if (pressed && held_us >= COFFEE_BREW_GESTURE_WINDOW_US) {
        input->brew_gesture = COFFEE_BREW_GESTURE_FLUSH;
        input->brew_gesture_rx_us = at_us;
    } else if (!pressed) {
        const bool tap = held_us <= COFFEE_BREW_GESTURE_WINDOW_US;
        input->brew_gesture = tap ? COFFEE_BREW_GESTURE_TAP :
            COFFEE_BREW_GESTURE_NONE;
        input->brew_gesture_rx_us = tap ? at_us : 0;
    }
}

typedef struct {
    uint64_t occurred_monotonic_us;
    uint64_t sd_total_bytes;
    uint64_t sd_free_bytes;
    uint32_t capture_queue_depth;
    uint32_t capture_queue_high_water;
    uint32_t capture_queue_dropped;
    uint32_t shot_queue_depth;
    uint32_t shot_queue_high_water;
    uint32_t shot_queue_dropped;
    uint32_t error_number;
    uint32_t bytes_written;
    uint32_t bytes_requested;
    uint32_t failed_latency_us;
    char path[COFFEE_LOG_NAME_BYTES];
    uint8_t valid;
    uint8_t stream_error;
    uint8_t sd_info_valid;
} coffee_capture_storage_failure_t;

typedef struct {
    uint64_t occurred_monotonic_us;
    uint64_t sd_total_bytes;
    uint64_t sd_free_bytes;
    uint32_t capture_queue_depth;
    uint32_t capture_queue_high_water;
    uint32_t capture_queue_dropped;
    uint32_t shot_queue_depth;
    uint32_t shot_queue_high_water;
    uint32_t shot_queue_dropped;
    uint32_t result_code;
    uint32_t extended_result_code;
    char vfs_error[48];
    uint8_t valid;
    uint8_t vfs_error_valid;
    uint8_t sd_info_valid;
} coffee_shot_store_storage_failure_t;

typedef struct {
    coffee_capture_storage_failure_t first_capture_failure;
    coffee_shot_store_storage_failure_t first_shot_store_failure;
} coffee_storage_failure_diagnostics_t;

typedef struct {
    uint8_t storage_state;
    char storage_error[64];
    char storage_operation[32];
    uint32_t storage_stack_min_free_bytes;
    char active_path[COFFEE_LOG_NAME_BYTES];
    uint64_t log_total_bytes;
    uint32_t log_files;
    uint32_t log_pruned_files;
    uint8_t resource_history_state;
    char resource_history_error[64];
    uint32_t resource_history_files;
    uint32_t resource_history_queue_depth;
    uint32_t resource_history_queue_high_water;
    uint32_t resource_history_dropped;
    uint32_t resource_history_errors;
    uint32_t resource_history_rows;
    uint32_t resource_history_recovered_tails;
    uint64_t resource_history_last_write_us;
    uint64_t resource_history_max_write_us;
    uint64_t resource_history_total_bytes;
    uint32_t storage_queue_depth;
    uint32_t storage_queue_high_water;
    uint32_t storage_dropped_records;
    uint8_t shot_store_state;
    uint32_t shot_history_revision;
    char shot_store_error[64];
    uint32_t shot_queue_depth;
    uint32_t shot_queue_high_water;
    uint32_t shot_queue_dropped;
    uint32_t shot_queue_capacity;
    uint8_t shot_queue_last_drop_event;
    uint64_t shot_queue_last_drop_us;
    /* Precommit episode drops (staging overflow or lost boundary). */
    uint32_t shot_admission_dropped;
    uint32_t shot_loss_generation;
    uint32_t storage_errors;
    uint64_t last_write_us;
    uint64_t max_write_us;
    uint64_t last_flush_us;
    uint64_t max_flush_us;
    uint32_t display_renders;
    uint32_t display_skipped;
    uint32_t display_stale_skipped;
    uint32_t display_manual_wakes;
    uint8_t display_awake;
    char display_power_reason[16];
    uint32_t display_sleep_transitions;
    uint32_t display_wake_transitions;
    uint64_t display_last_sleep_us;
    uint64_t display_last_wake_us;
    uint32_t display_last_sleep_uart_age_ms;
    uint64_t display_uart_activity_us;
    uint64_t display_sampled_at_us;
    uint32_t display_errors;
    uint8_t display_rotation;
    uint8_t display_rotation_requested;
    uint16_t display_width;
    uint16_t display_height;
    uint32_t display_geometry_generation;
    uint8_t display_rotation_pending;
    uint8_t display_rotation_error;
    // Content generation: identical publications refresh last_publish_us
    // without forcing the display task to redraw unchanged commands.
    uint32_t display_ui_generation;
    uint32_t display_ui_errors;
    uint16_t display_ui_command_count;
    uint8_t display_ui_available;
    uint8_t display_ui_storage_available;
    uint8_t display_ui_stale;
    uint64_t last_render_us;
    uint64_t last_push_us;
    uint64_t max_render_us;
    uint64_t max_push_us;
    uint64_t display_ui_last_publish_us;
    uint32_t telemetry_queue_depth;
    uint32_t telemetry_queue_high_water;
    uint32_t telemetry_dropped_records;
    uint32_t scale_input_capacity;
    uint32_t scale_input_depth;
    uint32_t scale_input_high_water;
    uint32_t scale_input_dropped;
    uint32_t scale_pending_capacity;
    uint32_t scale_pending_depth;
    uint32_t scale_pending_high_water;
    uint32_t scale_pending_dropped;
    uint32_t pressure_input_capacity;
    uint32_t pressure_input_depth;
    uint32_t pressure_input_high_water;
    uint32_t pressure_input_dropped;
    uint32_t pressure_pending_capacity;
    uint32_t pressure_pending_depth;
    uint32_t pressure_pending_high_water;
    uint32_t pressure_pending_dropped;
    coffee_shot_live_summary_t shot_live;
    uint8_t native_request_valid;
    uint64_t native_request_requested_monotonic_us;
    char native_request_shot_id[COFFEE_SHOT_ID_BYTES];
    uint8_t touch_input_available;
    uint32_t touch_events_overwritten;
} coffee_data_plane_status_t;

typedef struct {
    uint32_t run_generation;
    uint32_t lifecycle_epoch;
    uint32_t publication_generation;
    uint32_t telemetry_gap_generation;
    uint64_t admission_us;
    uint64_t read_us;
    uint8_t ready;
    coffee_brew_input_t brew_input;
    coffee_shot_live_summary_t shot_live;
    int32_t shot_reported_flow_cg_s;
    float target_output_g;
    uint8_t target_valid;
    uint8_t scale_sample_valid;
    uint8_t profile_yield_requested;
    uint8_t scale_address_type;
    uint8_t scale_address[6];
    uint32_t scale_generation;
    uint32_t scale_sequence;
    uint64_t scale_received_us;
    /* First coherent stop-input publication that includes this sample. */
    uint64_t scale_published_us;
} coffee_stop_input_snapshot_t;

typedef struct {
    uint32_t lifecycle_epoch;
    uint32_t run_generation;
    uint32_t capture_sequence_cutoff;
    uint64_t admission_us;
    uint32_t publication_generation;
    uint8_t run_active;
    uint8_t snapshot_published;
    coffee_stop_input_snapshot_t snapshot;
} coffee_stop_input_cache_t;

typedef struct {
    uint8_t valid;
    uint8_t preinfusion_enabled;
    uint8_t preinfusion_start_percent;
    uint8_t pump_strength_percent;
    uint16_t preinfusion_target_pressure_mbar;
    uint8_t profile_kind;
    uint8_t recording_update_pending;
    uint32_t recipe_revision;
    uint64_t requested_us;
    uint64_t admission_us;
    uint64_t execution_start_us;
    float target_temperature_c;
    float profile_entry_temperature_c;
    float target_time_s;
    float target_output_g;
    float target_flow_g_s;
    float bloom_duration_s;
    float pressurized_bloom_duration_s;
    uint64_t flow_ramp_complete_us;
    float output_so_far_g;
    uint8_t flow_ramp_complete;
    uint8_t reserved2[3];
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char recipe_id[COFFEE_SHOT_ID_BYTES];
} coffee_brew_request_snapshot_t;

/* Compact measurements prepared by telemetry and consumed by the brew owner.
 * Identity and receive times keep a cached sample from becoming a new sample
 * on each common control tick. */
typedef struct {
    uint64_t captured_us;
    uint64_t pressure_received_us;
    uint64_t scale_received_us;
    uint32_t pressure_sequence;
    uint32_t scale_generation;
    uint32_t scale_sequence;
    uint32_t scale_flow_epoch;
    uint32_t auto_stop_owner_id;
    uint32_t auto_stop_run_generation;
    uint32_t auto_stop_lifecycle_epoch;
    uint64_t auto_stop_admitted_us;
    int32_t filtered_pressure_mbar;
    int32_t reported_flow_cg_s;
    uint8_t pressure_valid;
    uint8_t pressure_fresh;
    uint8_t scale_valid;
    uint8_t scale_flow_valid;
    uint8_t machine_stop_observed;
    uint8_t auto_stop_pending;
    uint8_t auto_stop_complete;
    uint8_t reserved;
} coffee_brew_pump_measurements_t;

/* The small recipe subset needed to initialize the shot-local pump owner. */
typedef struct {
    uint8_t valid;
    uint8_t preinfusion_enabled;
    uint8_t preinfusion_start_percent;
    uint8_t pump_strength_percent;
    uint16_t preinfusion_target_pressure_mbar;
    uint8_t profile_kind;
    uint8_t reserved;
    uint32_t recipe_revision;
    float target_output_g;
    float target_time_s;
    float bloom_duration_s;
    float pressurized_bloom_duration_s;
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char recipe_id[COFFEE_SHOT_ID_BYTES];
} coffee_brew_pump_recipe_t;

typedef struct {
    coffee_shot_preinfusion_t preinfusion;
    uint64_t flow_ramp_complete_us;
    uint8_t flow_ramp_complete;
    uint8_t profile_active, profile_stage, profile_pump;
    uint8_t profile_exit, profile_exit_stage, profile_exit_rule, profile_global_exit;
    uint8_t profile_path_unavailable;
    uint8_t profile_pump_on;
    float profile_target, profile_temperature_c, profile_water_ml;
    float profile_fraction, profile_inlet_ml_s, profile_goal_g;
} coffee_brew_pump_decision_status_t;

typedef struct {
    coffee_brew_input_t input;
    uint64_t machine_powered_at_us;
    coffee_shot_live_summary_t shot_live;
    coffee_temperature_learning_control_state_t temperature_learning;
    char runtime_id[COFFEE_SHOT_RUNTIME_BYTES];
    uint32_t stop_input_run_generation;
    uint32_t stop_input_lifecycle_epoch;
    uint32_t temperature_learning_reset_epoch;
    uint8_t preinfusion_enabled;
    uint8_t preinfusion_failure_reason;
    uint16_t preinfusion_reserved;
    uint32_t preinfusion_generation;
    char preinfusion_shot_id[COFFEE_SHOT_ID_BYTES];
    coffee_brew_request_snapshot_t native_request;
    coffee_brew_pump_measurements_t pump_measurements;
    coffee_brew_pump_recipe_t pump_recipe;
    coffee_brew_pump_decision_status_t pump_decision;
    uint8_t selected_recipe_valid;
    uint8_t selected_recipe_reserved[3];
    float selected_recipe_target_temperature_c;
} coffee_brew_runtime_snapshot_t;

typedef enum {
    COFFEE_BREW_LIFECYCLE_REQUEST = 1,
    COFFEE_BREW_LIFECYCLE_ADMISSION = 2,
    COFFEE_BREW_LIFECYCLE_START = 3,
    COFFEE_BREW_LIFECYCLE_NORMAL_START = 4,
    COFFEE_BREW_LIFECYCLE_STOP = 5,
    COFFEE_BREW_LIFECYCLE_CANCEL = 6,
    COFFEE_BREW_LIFECYCLE_WEIGHT_STOP = 7,
    COFFEE_BREW_LIFECYCLE_PUMP_ON = 8,
} coffee_brew_lifecycle_kind_t;

static inline uint32_t coffee_stop_input_next_epoch(uint32_t current) {
    ++current;
    return current == 0 ? 1 : current;
}

/* Caller protects the cache with data_plane's existing s_lock. */
static inline void coffee_stop_input_cache_begin(
    coffee_stop_input_cache_t *cache, uint32_t run_generation,
    uint64_t admission_us, uint32_t capture_sequence_cutoff) {
    cache->lifecycle_epoch =
        coffee_stop_input_next_epoch(cache->lifecycle_epoch);
    cache->run_generation = run_generation;
    cache->admission_us = admission_us;
    cache->capture_sequence_cutoff = capture_sequence_cutoff;
    cache->run_active = 1;
    cache->snapshot_published = 0;
}

static inline bool coffee_stop_input_cache_invalidate(
    coffee_stop_input_cache_t *cache, uint32_t run_generation) {
    if (cache->run_generation != run_generation ||
        (!cache->run_active && !cache->snapshot_published)) return false;
    cache->lifecycle_epoch =
        coffee_stop_input_next_epoch(cache->lifecycle_epoch);
    cache->run_active = 0;
    cache->snapshot_published = 0;
    return true;
}

static inline bool coffee_stop_input_build_snapshot(
    coffee_stop_input_snapshot_t *snapshot, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admission_us,
    const coffee_brew_input_t *brew_input,
    const coffee_shot_live_summary_t *shot_live, bool target_valid,
    float target_output_g, bool scale_sample_valid, uint64_t scale_received_us,
    uint32_t scale_generation, uint32_t scale_sequence,
    uint8_t scale_address_type, const uint8_t scale_address[6]) {
    if (snapshot == NULL || run_generation == 0 || lifecycle_epoch == 0 ||
        admission_us == 0 || brew_input == NULL || shot_live == NULL ||
        (scale_sample_valid && scale_address == NULL)) return false;
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->run_generation = run_generation;
    snapshot->lifecycle_epoch = lifecycle_epoch;
    snapshot->telemetry_gap_generation =
        brew_input->telemetry_gap_generation;
    snapshot->admission_us = admission_us;
    snapshot->brew_input = *brew_input;
    snapshot->shot_live = *shot_live;
    snapshot->ready = brew_input->gicar_known && brew_input->lcc_known &&
        brew_input->timer_known && brew_input->last_gicar_rx_us >= admission_us &&
        brew_input->last_lcc_rx_us >= admission_us &&
        brew_input->brew_button_rx_us >= admission_us;
    snapshot->target_valid = target_valid ? 1U : 0U;
    snapshot->target_output_g = target_valid ? target_output_g : 0.0f;
    snapshot->scale_sample_valid = scale_sample_valid ? 1U : 0U;
    snapshot->scale_received_us = scale_sample_valid ? scale_received_us : 0;
    snapshot->scale_generation = scale_sample_valid ? scale_generation : 0;
    snapshot->scale_sequence = scale_sample_valid ? scale_sequence : 0;
    snapshot->scale_address_type = scale_sample_valid ? scale_address_type : 0;
    if (scale_sample_valid)
        memcpy(snapshot->scale_address, scale_address,
               sizeof(snapshot->scale_address));
    return true;
}

static inline bool coffee_stop_input_cache_commit(
    coffee_stop_input_cache_t *cache, uint32_t run_generation,
    uint32_t lifecycle_epoch,
    const coffee_stop_input_snapshot_t *snapshot) {
    if (cache == NULL || snapshot == NULL || !cache->run_active ||
        cache->run_generation != run_generation ||
        cache->lifecycle_epoch != lifecycle_epoch ||
        snapshot->run_generation != run_generation ||
        snapshot->lifecycle_epoch != lifecycle_epoch) return false;
    cache->publication_generation =
        coffee_stop_input_next_epoch(cache->publication_generation);
    cache->snapshot = *snapshot;
    cache->snapshot.publication_generation = cache->publication_generation;
    cache->snapshot_published = 1;
    return true;
}

static inline bool coffee_stop_input_cache_copy(
    const coffee_stop_input_cache_t *cache, uint32_t run_generation,
    coffee_stop_input_snapshot_t *snapshot) {
    if (cache == NULL || snapshot == NULL || !cache->run_active ||
        !cache->snapshot_published ||
        cache->run_generation != run_generation)
        return false;
    *snapshot = cache->snapshot;
    return true;
}

static inline bool coffee_stop_input_sequence_after(uint32_t sequence,
                                                     uint32_t cutoff) {
    const uint32_t distance = sequence - cutoff;
    return distance != 0 && distance < 0x80000000U;
}

typedef struct {
    char name[COFFEE_LOG_NAME_BYTES];
    uint64_t size_bytes;
} coffee_log_file_t;

typedef struct {
    uint32_t id;
    uint8_t kind;
    uint8_t state;
    uint8_t eof;
    uint16_t length;
    uint32_t next_offset;
    uint32_t storage_queue_us;
    uint32_t sqlite_us;
    uint32_t c_json_us;
    uint32_t payload_copy_us;
    int16_t target_tenths;
    char file_name[COFFEE_LOG_NAME_BYTES];
    char error[96];
    uint8_t bytes[COFFEE_LOG_PAGE_MAX];
} coffee_data_job_t;

typedef enum {
    COFFEE_SHOT_REQUEST_RECIPE_CREATE = 1,
    COFFEE_SHOT_REQUEST_RECIPE_REVISE,
    COFFEE_SHOT_REQUEST_RECIPE_ARCHIVE,
    COFFEE_SHOT_REQUEST_RECIPE_SELECT,
    COFFEE_SHOT_REQUEST_RECIPE_DETAIL,
    COFFEE_SHOT_REQUEST_RECIPE_PAGE,
    COFFEE_SHOT_REQUEST_SHOT_PAGE,
    COFFEE_SHOT_REQUEST_SHOT_DETAIL,
    COFFEE_SHOT_REQUEST_SHOT_SAMPLES,
    COFFEE_SHOT_REQUEST_SHOT_SCALE_EVENTS,
    COFFEE_SHOT_REQUEST_SHOT_PRESSURE_EVENTS,
    COFFEE_SHOT_REQUEST_STOP_LEARNING_UPDATE,
    COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET,
    COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET,
    COFFEE_SHOT_REQUEST_RECORDING_SAMPLES,
    COFFEE_SHOT_REQUEST_RECORDING_SCALE_EVENTS,
    COFFEE_SHOT_REQUEST_RECORDING_PRESSURE_EVENTS,
    COFFEE_SHOT_REQUEST_FLOW_DEBUG_PAGE,
    COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE,
    COFFEE_SHOT_REQUEST_REVIEW_GET,
    COFFEE_SHOT_REQUEST_REVIEW_SAVE,
} coffee_shot_request_kind_t;

typedef struct {
    int64_t from_utc_us;
    int64_t to_utc_us;
    int64_t snapshot_rowid;
    int64_t cursor_start_utc_us;
    uint8_t has_snapshot;
    uint8_t has_cursor;
} coffee_shot_statistics_page_request_t;

typedef struct {
    uint8_t kind;
    uint8_t include_archived;
    uint16_t limit;
    uint8_t recording_columns;
    uint8_t exclude_drafts;
    uint32_t job_id;
    uint32_t revision;
    uint32_t offset;
    uint64_t submitted_at_us;
    char id[COFFEE_SHOT_ID_BYTES];
    coffee_shot_recipe_input_t recipe;
    union {
        coffee_stop_learning_update_t stop_learning;
        coffee_shot_review_t review;
        union {
            char temperature_learning_profile_key[
                COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES];
            coffee_shot_statistics_page_request_t statistics_page;
        } payload;
    };
} coffee_shot_request_t;

typedef struct {
    uint8_t loaded;
    uint8_t pending;
    uint8_t available;
    uint8_t reserved;
    uint32_t revision;
    int32_t correction_cg;
    char profile_key[COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES];
    char last_trained_shot_id[COFFEE_SHOT_ID_BYTES];
    char error[COFFEE_SHOT_ERROR_BYTES];
} coffee_stop_learning_runtime_status_t;

typedef struct {
    char transaction_id[COFFEE_OTA_ID_BYTES];
    char sha256[COFFEE_OTA_ID_BYTES];
    char release_id[COFFEE_OTA_ID_BYTES];
    char previous_release_id[COFFEE_OTA_ID_BYTES];
    char error[96];
    uint32_t size_bytes;
    uint32_t received_bytes;
    uint32_t write_batches;
    uint64_t write_total_us;
    uint64_t write_max_us;
    uint32_t journal_generation;
    uint8_t journal_phase;
    uint8_t state;
    uint8_t backend;
    uint8_t slot;
    uint8_t authority_state;
    uint8_t good_slot;
    uint32_t generation;
} coffee_ota_upload_status_t;

enum {
    COFFEE_OTA_BACKEND_LEGACY = 0,
    COFFEE_OTA_BACKEND_DUAL_SLOT = 1,
};

typedef enum {
    COFFEE_DISPLAY_CAPTURE_OK = 0,
    COFFEE_DISPLAY_CAPTURE_INVALID_ID,
    COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME,
    COFFEE_DISPLAY_CAPTURE_BUSY,
    COFFEE_DISPLAY_CAPTURE_NOT_FOUND,
    COFFEE_DISPLAY_CAPTURE_ID_MISMATCH,
    COFFEE_DISPLAY_CAPTURE_NOT_READY,
    COFFEE_DISPLAY_CAPTURE_INVALID_RANGE,
    COFFEE_DISPLAY_CAPTURE_UNAVAILABLE,
} coffee_display_capture_result_t;

typedef struct {
    char capture_id[COFFEE_DISPLAY_CAPTURE_ID_BYTES];
    char error[32];
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint32_t byte_count;
    uint32_t presented_generation;
    uint64_t presented_at_us;
    uint64_t captured_at_us;
    uint32_t display_geometry_generation;
    uint8_t rotation;
    uint8_t state;
    uint8_t display_awake;
} coffee_display_capture_status_t;

#ifdef __cplusplus
extern "C" {
#endif

enum {
    COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING = 1U << 0,
    COFFEE_CONTROL_OWNER_WAKE_CONTROL = 1U << 1,
    COFFEE_CONTROL_OWNER_WAKE_UI = 1U << 2,
};

bool coffee_data_plane_start(void);
bool coffee_data_plane_control_owner_wake_init(void);
void coffee_data_plane_control_owner_wake(void);
void coffee_data_plane_control_owner_wake_ui(void);
void coffee_data_plane_control_owner_wake_for_scale(void);
uint32_t coffee_data_plane_control_owner_wait(int32_t timeout_ms);
void coffee_data_plane_startup_confirmed(void);
void coffee_data_plane_start_error(char *buffer, size_t capacity);
uint32_t coffee_data_plane_ota_upload_stream(const char *transaction_id,
    uint32_t offset, int socket_fd, const uint8_t *prefix,
    uint16_t prefix_length, uint32_t length);
void coffee_data_plane_set_identity(const char *runtime_id,
                                    const char *profile_revision,
                                    const char *firmware_revision,
                                    const char *transport_revision);
void coffee_data_plane_capture(const coffee_capture_record_t *record);
void coffee_data_plane_stop_input_run_begin(uint32_t run_generation,
    uint64_t admission_us, uint32_t capture_sequence_cutoff);
void coffee_data_plane_stop_input_run_invalidate(uint32_t run_generation);
bool coffee_data_plane_stop_input_snapshot(uint32_t run_generation,
    coffee_stop_input_snapshot_t *snapshot);
bool coffee_data_plane_stop_learning_completion(uint32_t expected_sequence,
    coffee_shot_completed_summary_t *summary);
bool coffee_data_plane_scale_event(const coffee_shot_scale_event_t *event);
bool coffee_data_plane_pressure_event(const coffee_pressure_event_t *event);
bool coffee_data_plane_pressure_status(coffee_pressure_status_t *status);
bool coffee_data_plane_snapshot(coffee_machine_snapshot_t *snapshot);
bool coffee_data_plane_brew_input(coffee_brew_input_t *input);
bool coffee_data_plane_brew_runtime_snapshot(
    coffee_brew_runtime_snapshot_t *snapshot);
void coffee_data_plane_brew_request_snapshot(coffee_brew_request_snapshot_t *request);
bool coffee_data_plane_brew_pump_decision_step(
    const coffee_brew_runtime_snapshot_t *snapshot,
    coffee_brew_pump_decision_status_t *status);
bool coffee_data_plane_brew_lifecycle(uint8_t kind, uint64_t at_us,
                                      uint8_t terminal_status,
                                      uint8_t thermal_close_reason,
                                      const char *stop_reason);
uint32_t coffee_data_plane_temperature_learning_reset(
    const char *profile_key);
bool coffee_data_plane_temperature_learning_status(
    coffee_temperature_learning_runtime_status_t *status);
bool coffee_data_plane_flow_debug_capture_configure(bool enabled);
bool coffee_data_plane_flow_debug_capture_status(
    coffee_pump_flow_debug_status_t *status);
int coffee_data_plane_brew_asset_prepare(void);
bool coffee_data_plane_brew_asset_begin(uint32_t token, uint32_t size_bytes,
                                        const char *sha256);
bool coffee_data_plane_brew_asset_write(uint32_t token, uint32_t offset,
                                        const uint8_t *bytes, size_t length);
bool coffee_data_plane_brew_asset_commit(uint32_t token);
void coffee_data_plane_brew_asset_abort(uint32_t token);
int coffee_data_plane_brew_asset_writer_state(uint32_t token);
bool coffee_data_plane_machine_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_machine_event_batch_t *batch);
bool coffee_data_plane_touch_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_touch_event_batch_t *batch);
bool coffee_data_plane_status(coffee_data_plane_status_t *status);
bool coffee_data_plane_storage_failure_diagnostics(
    coffee_storage_failure_diagnostics_t *diagnostics);
bool coffee_data_plane_resource_submit(const char *line, size_t length);
bool coffee_data_plane_live_recipe(coffee_shot_recipe_t *recipe);
bool coffee_data_plane_display_ui_validate(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph);
bool coffee_data_plane_display_ui_validate_for_geometry(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph,
    uint32_t expected_geometry_generation);
coffee_display_ui_command_t *coffee_data_plane_display_ui_parser_buffer(void);
coffee_display_ui_graph_t *coffee_data_plane_display_ui_graph_parser_buffer(void);
bool coffee_data_plane_display_ui_wake(const char *expected_runtime,
                                       uint8_t seconds);
bool coffee_data_plane_display_rotation_initialize(uint8_t rotation);
bool coffee_data_plane_display_rotation_request(uint8_t rotation);
bool coffee_data_plane_display_ui_submit(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph);
bool coffee_data_plane_display_ui_submit_for_geometry(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph,
    uint32_t expected_geometry_generation);
bool coffee_data_plane_display_ui_acquire(
    const coffee_display_ui_command_t **commands, size_t *count,
    const coffee_display_ui_graph_t **graph, uint32_t *generation);
bool coffee_data_plane_display_ui_acquire_for_geometry(
    const coffee_display_ui_command_t **commands, size_t *count,
    const coffee_display_ui_graph_t **graph, uint32_t *generation,
    uint32_t *geometry_generation);
void coffee_data_plane_display_ui_release(void);
void coffee_data_plane_display_ui_error(void);
coffee_display_capture_result_t coffee_data_plane_display_capture_request(
    const char *capture_id, const char *expected_runtime,
    coffee_display_capture_status_t *status);
coffee_display_capture_result_t coffee_data_plane_display_capture_status(
    const char *capture_id, const char *expected_runtime,
    coffee_display_capture_status_t *status);
coffee_display_capture_result_t coffee_data_plane_display_capture_read(
    const char *capture_id, const char *expected_runtime, uint32_t offset,
    uint16_t length, uint8_t *output,
    coffee_display_capture_status_t *status);
coffee_display_capture_result_t coffee_data_plane_display_capture_release(
    const char *capture_id, const char *expected_runtime);
uint32_t coffee_data_plane_set_target(float temperature_c);
bool coffee_data_plane_set_target_profile(float temperature_c);
bool coffee_data_plane_set_steam_target_profile(float temperature_c);
size_t coffee_data_plane_log_files(coffee_log_file_t *files, size_t capacity);
uint32_t coffee_data_plane_request_log_range(const char *name,
                                              uint32_t offset,
                                              uint16_t length);
uint32_t coffee_data_plane_shot_submit(const coffee_shot_request_t *request);
bool coffee_data_plane_stop_learning_status(
    coffee_stop_learning_runtime_status_t *status);
bool coffee_data_plane_selected_recipe(coffee_shot_recipe_t *recipe);
void coffee_data_plane_sound_settings_set(uint8_t volume, bool muted);
void coffee_data_plane_sound_settings_get(uint8_t *volume, bool *muted);
void coffee_data_plane_display_sleep_settings_set(bool enabled, bool scheduled,
    uint16_t start_minute, uint16_t end_minute);
bool coffee_data_plane_pump_strength_status(
    coffee_pump_strength_status_t *status);
bool coffee_data_plane_pump_interface_select(
    uint8_t mode, uint32_t expected_idle_generation);
void coffee_data_plane_pump_strength_startup_notify(void);
bool coffee_data_plane_pump_strength_override(
    uint32_t percent, const char *expected_shot_id,
    uint32_t expected_idle_generation);
bool coffee_data_plane_pump_strength_auto_stop_admit(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admitted_us);
bool coffee_data_plane_pump_strength_auto_stop_cancel(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch);
bool coffee_data_plane_pump_strength_reset(
    const char *expected_shot_id, uint32_t expected_idle_generation);
bool coffee_data_plane_steam_water_ready(void);
/* Temporarily set the existing pump-strength owner to 100% for ready flush. */
bool coffee_data_plane_brew_flush_override(bool active);
bool coffee_data_plane_pump_flow_configure(
    bool enabled, uint32_t delay_ms, uint32_t expected_revision);
bool coffee_data_plane_pump_flow_configure_settings(
    const coffee_pump_flow_settings_t *settings,
    uint32_t expected_revision);
bool coffee_data_plane_pump_flow_configure_model(
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    uint32_t expected_revision);
bool coffee_data_plane_pump_flow_configure_state(
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_learning_state_t *learning_state,
    uint32_t expected_revision);
bool coffee_data_plane_pump_flow_shot_fit(const char *shot_id,
    uint32_t expected_revision, coffee_pump_flow_shot_fit_t *fit);
bool coffee_data_plane_pump_flow_learning_commit(const char *shot_id,
    uint32_t expected_revision,
    const coffee_pump_flow_learning_state_t *learning);
bool coffee_data_plane_job(uint32_t job_id, coffee_data_job_t *job);
bool coffee_data_plane_job_payload(uint32_t job_id, uint32_t offset,
                                   uint8_t *bytes, uint16_t capacity,
                                   uint16_t *length, uint16_t *total_length);
uint32_t coffee_data_plane_ota_upload_begin(const char *transaction_id,
                                            uint32_t size_bytes,
                                            const char *sha256,
                                            const char *release_id);
uint32_t coffee_data_plane_ota_candidate_restore(
    const char *transaction_id, uint32_t size_bytes, const char *sha256,
    const char *release_id);
uint32_t coffee_data_plane_ota_upload_complete(const char *transaction_id);
uint32_t coffee_data_plane_ota_activate(const char *transaction_id,
                                        bool machine_off);
bool coffee_data_plane_ota_status(const char *transaction_id,
                                  coffee_ota_upload_status_t *status);
uint32_t coffee_data_plane_ota_confirm_boot(const char *release_id);
uint32_t coffee_data_plane_usb_ota_poc_provision(
    bool machine_off, uint32_t size_bytes, const char *sha256,
    const char *release_id);
uint32_t coffee_data_plane_usb_ota_poc_activate(bool machine_off);
uint32_t coffee_data_plane_usb_ota_poc_activate_expected(
    bool machine_off, uint32_t expected_generation, uint8_t expected_slot,
    uint32_t expected_size_bytes, const char *expected_sha256,
    const char *expected_release_id);
bool coffee_data_plane_usb_ota_poc_status(
    coffee_usb_ota_poc_lookup_t *lookup,
    coffee_usb_ota_poc_record_t *record);
bool coffee_data_plane_usb_ota_poc_diagnostics(
    coffee_usb_ota_poc_diagnostics_t *diagnostics);
bool coffee_data_plane_usb_ota_poc_receive_begin(
    uint32_t size_bytes, const char *sha256, const char *release_id,
    bool machine_off, bool fail_candidate_boot,
    uint8_t **buffer, uint32_t *lease,
    uint8_t *target_slot, uint32_t *generation);
bool coffee_data_plane_usb_ota_poc_receive_write(
    uint32_t lease, uint32_t length, uint32_t *received_bytes);
bool coffee_data_plane_usb_ota_poc_receive_finish(
    uint32_t lease, coffee_usb_ota_poc_receive_stats_t *stats,
    coffee_usb_ota_poc_record_t *record);
bool coffee_data_plane_usb_ota_poc_receive_abort(uint32_t lease);
bool coffee_data_plane_usb_ota_poc_http_receive_begin(
    bool machine_off, uint32_t size_bytes, const char *sha256,
    const char *release_id);
uint32_t coffee_data_plane_usb_ota_poc_http_receive_stream(
    const char *transaction_id, uint32_t offset, int socket_fd,
    const uint8_t *prefix, uint16_t prefix_length, uint32_t length);
bool coffee_data_plane_usb_ota_poc_http_receive_complete(
    const char *transaction_id);
bool coffee_data_plane_usb_ota_poc_http_receive_abort(
    const char *transaction_id);

#ifdef __cplusplus
}
#endif

#endif
