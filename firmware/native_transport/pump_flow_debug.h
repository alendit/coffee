#ifndef COFFEE_PUMP_FLOW_DEBUG_H
#define COFFEE_PUMP_FLOW_DEBUG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pump_strength_status.h"

#define COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION 1U
#define COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT 2U
#define COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT 640U
#define COFFEE_PUMP_FLOW_DEBUG_COMMANDS_PER_SLOT 640U
#define COFFEE_PUMP_FLOW_DEBUG_PAGE_MAX 16U
#define COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX 384U

typedef enum {
    COFFEE_PUMP_FLOW_DEBUG_SLOT_FREE = 0,
    COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE = 1,
    COFFEE_PUMP_FLOW_DEBUG_SLOT_READY = 2,
    COFFEE_PUMP_FLOW_DEBUG_SLOT_ENDING = 3,
} coffee_pump_flow_debug_slot_state_t;

typedef enum {
    COFFEE_PUMP_FLOW_DEBUG_COMMAND_ACK = 1,
    COFFEE_PUMP_FLOW_DEBUG_COMMAND_FAILED = 2,
    COFFEE_PUMP_FLOW_DEBUG_COMMAND_STALE = 3,
} coffee_pump_flow_debug_command_result_t;

typedef enum {
    COFFEE_PUMP_FLOW_DEBUG_ROW_START_SNAPSHOT = 1,
    COFFEE_PUMP_FLOW_DEBUG_ROW_DECISION = 2,
    COFFEE_PUMP_FLOW_DEBUG_ROW_COMMAND = 3,
    COFFEE_PUMP_FLOW_DEBUG_ROW_END_SNAPSHOT = 4,
} coffee_pump_flow_debug_row_kind_t;

enum {
    COFFEE_PUMP_FLOW_DEBUG_PRESSURE_VALID = 1U << 0,
    COFFEE_PUMP_FLOW_DEBUG_SCALE_VALID = 1U << 1,
    COFFEE_PUMP_FLOW_DEBUG_RAMP_COMPLETE = 1U << 2,
    COFFEE_PUMP_FLOW_DEBUG_PRESSURE_LIMITED = 1U << 3,
    COFFEE_PUMP_FLOW_DEBUG_LEARNING_CONTEXT_VALID = 1U << 5,
    COFFEE_PUMP_FLOW_DEBUG_LEARNER_UPDATED = 1U << 6,
    COFFEE_PUMP_FLOW_DEBUG_ACKNOWLEDGED = 1U << 7,
    COFFEE_PUMP_FLOW_DEBUG_STAGED = 1U << 8,
    COFFEE_PUMP_FLOW_DEBUG_PRESSURE_RAMP = 1U << 9,
};

typedef struct {
    uint16_t format_version;
    uint16_t flags;
    char runtime_id[COFFEE_SHOT_RUNTIME_BYTES];
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char recipe_id[COFFEE_SHOT_ID_BYTES];
    uint32_t recipe_revision;
    uint32_t flow_revision;
    uint32_t model_revision;
    uint64_t shot_start_us;
    uint64_t captured_us;
    coffee_pump_flow_settings_t settings;
    coffee_pump_flow_model_t model;
    coffee_pump_flow_learning_state_t posterior;
} coffee_pump_flow_debug_snapshot_t;

typedef struct {
    uint32_t sequence;
    uint32_t pressure_sequence;
    uint32_t scale_sequence;
    uint32_t independent_observations;
    uint64_t decision_us;
    uint64_t pressure_received_us;
    uint64_t scale_received_us;
    int32_t pressure_mbar;       /* millibars */
    int32_t weight_cg;           /* centigrams */
    int32_t reported_flow_cg_s;  /* centigrams per second */
    float target_flow_g_s;
    float predicted_flow_g_s;
    float target_drive_percent;
    float observed_prediction_error_g_s;
    uint8_t desired_percent;
    uint8_t acknowledged_percent;
    uint16_t flags;
    int16_t flow_error_percent;
    uint8_t stage;
    uint8_t profile_pump;
    float forecast_bar;
    float preview_bar;
    float shadow_drive_percent;
} coffee_pump_flow_debug_decision_t;

typedef struct {
    uint32_t sequence;
    uint32_t desired_generation;
    uint64_t sent_us;
    uint64_t acknowledged_us;
    uint64_t retry_deadline_us;
    uint64_t finished_us;
    uint8_t percent;
    uint8_t result;
    uint8_t interface_mode;
    uint8_t reserved;
} coffee_pump_flow_debug_command_t;

typedef struct coffee_pump_flow_debug_slot {
    uint8_t state;
    uint8_t end_snapshot_valid;
    uint16_t reserved;
    uint32_t next_sequence;
    uint32_t decision_count;
    uint32_t command_count;
    uint32_t pending_commands;
    uint32_t dropped_decisions;
    uint32_t dropped_commands;
    coffee_pump_flow_debug_snapshot_t start_snapshot;
    coffee_pump_flow_debug_snapshot_t end_snapshot;
    coffee_pump_flow_debug_decision_t decisions[
        COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT];
    coffee_pump_flow_debug_command_t commands[
        COFFEE_PUMP_FLOW_DEBUG_COMMANDS_PER_SLOT];
} coffee_pump_flow_debug_slot_t;

typedef struct {
    uint8_t enabled;
    uint8_t active;
    uint16_t reserved;
    uint32_t decision_capacity;
    uint32_t command_capacity;
    uint32_t dropped_decisions;
    uint32_t dropped_commands;
    uint32_t dropped_shots;
    uint32_t storage_errors;
    char active_shot_id[COFFEE_SHOT_ID_BYTES];
    char error[64];
} coffee_pump_flow_debug_status_t;

#pragma pack(push, 1)
/* V1 wire rows are packed little-endian. All *_us timestamps are monotonic
 * microseconds; flow and pressure use the units named below and existing
 * settings use grams/second and per bar. */
typedef struct {
    uint16_t format_version;
    uint16_t flags;
    char runtime_id[COFFEE_SHOT_RUNTIME_BYTES];
    uint32_t flow_revision;
    uint32_t model_revision;
    uint32_t recipe_revision;
    uint64_t captured_us;
    uint64_t shot_start_us;
    uint16_t delay_ms;
    uint16_t max_pressure_mbar;
    float drive_slew_percent_per_s; /* Reserved V1 wire field; always zero. */
    float drive_exponent;
    float pressure_coefficient_per_bar;
    float delay_learning_rate;
    float log_flow_observation_noise_sd;
    float posterior_process_noise_per_shot;
    uint8_t flow_valid;
    uint8_t pressure_valid;
    uint16_t flow_cg_s[COFFEE_PUMP_FLOW_CALIBRATION_POINTS];
    uint16_t pressure_mbar[COFFEE_PUMP_FLOW_CALIBRATION_POINTS];
    uint32_t independent_observations;
    uint32_t delay_observations;
    uint32_t completed_shots;
    uint32_t dropped_decisions;
    uint32_t dropped_commands;
    uint16_t posterior_delay_ms;
    float posterior_mean_drive_exponent;
    float posterior_mean_pressure_coefficient_per_bar;
    float covariance_nn;
    float covariance_nk;
    float covariance_kk;
    float delay_log_evidence[COFFEE_PUMP_FLOW_DELAY_CANDIDATES];
} coffee_pump_flow_debug_snapshot_wire_t;

typedef struct {
    uint16_t format_version;
    uint16_t flags;
    uint32_t sequence;
    uint32_t pressure_sequence;
    uint32_t scale_sequence;
    uint32_t independent_observations;
    uint64_t decision_us;
    uint64_t pressure_received_us;
    uint64_t scale_received_us;
    int32_t pressure_mbar;
    int32_t weight_cg;
    int32_t reported_flow_cg_s;
    float target_flow_g_s;
    float predicted_flow_g_s;
    float target_drive_percent;
    float observed_prediction_error_g_s;
    uint8_t desired_percent;
    uint8_t acknowledged_percent;
    /* Optional V1 tail: older decisions end immediately before this field. */
    int16_t flow_error_percent;
    /* Staged decisions only. Shadow values are NaN outside a usable ramp. */
    uint8_t stage;
    uint8_t profile_pump;
    float forecast_bar;
    float preview_bar;
    float shadow_drive_percent;
} coffee_pump_flow_debug_decision_wire_t;

typedef struct {
    uint16_t format_version;
    uint16_t flags;
    uint32_t sequence;
    uint32_t desired_generation;
    uint64_t sent_us;
    uint64_t acknowledged_us;
    uint64_t retry_deadline_us;
    uint64_t finished_us;
    uint8_t percent;
    uint8_t result;
    uint8_t interface_mode;
} coffee_pump_flow_debug_command_wire_t;
#pragma pack(pop)

typedef struct {
    uint64_t sequence;
    uint64_t at_us;
    uint16_t payload_length;
    uint8_t kind;
    uint8_t format_version;
    uint8_t payload[COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX];
} coffee_pump_flow_debug_page_record_t;

typedef struct coffee_pump_flow_debug_page {
    uint16_t count;
    uint32_t next_offset;
    uint8_t eof;
    coffee_pump_flow_debug_page_record_t records[
        COFFEE_PUMP_FLOW_DEBUG_PAGE_MAX];
} coffee_pump_flow_debug_page_t;

#if defined(__cplusplus) && !defined(ESP_PLATFORM)
extern "C" size_t coffee_debug_json(const coffee_pump_flow_debug_page_t *,
    const char *, uint32_t, char *, size_t);
#endif

#ifdef __cplusplus
static_assert(sizeof(coffee_pump_flow_debug_snapshot_wire_t) <=
              COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX,
              "flow debug snapshot wire record exceeds its page payload");
static_assert(sizeof(coffee_pump_flow_debug_decision_wire_t) <=
              COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX,
              "flow debug decision wire record exceeds its page payload");
static_assert(sizeof(coffee_pump_flow_debug_command_wire_t) <=
              COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX,
              "flow debug command wire record exceeds its page payload");
static_assert(sizeof(coffee_pump_flow_debug_slot_t) *
              COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT <= 512U * 1024U,
              "flow debug PSRAM slots exceed the capture memory budget");
#endif

#endif
