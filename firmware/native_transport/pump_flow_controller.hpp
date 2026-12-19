#ifndef COFFEE_PUMP_FLOW_CONTROLLER_HPP
#define COFFEE_PUMP_FLOW_CONTROLLER_HPP

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pump_strength_status.h"
#include "pump_flow_model.hpp"

static const float COFFEE_PUMP_FLOW_DEFAULT_DRIVE_EXPONENT = 1.7822627f;
static const float COFFEE_PUMP_FLOW_DEFAULT_PRESSURE_COEFFICIENT_PER_BAR =
    0.1591696f;
static const float COFFEE_PUMP_FLOW_DEFAULT_DELAY_LEARNING_RATE = 0.1f;
static const float COFFEE_PUMP_FLOW_DEFAULT_LOG_FLOW_OBSERVATION_NOISE_SD =
    0.08f;
static const uint16_t COFFEE_PUMP_FLOW_DEFAULT_MAX_PRESSURE_MBAR = 9000U;
static const uint64_t COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US = 500000ULL;
static const int32_t COFFEE_PUMP_FLOW_MAX_REPORTED_CG_S = 1000;
static const float COFFEE_PUMP_FLOW_LEARNING_MIN_FLOW_G_S = 0.2f;
static const uint64_t COFFEE_PUMP_FLOW_LEARNING_QUALIFY_US = 1000000ULL;

typedef struct {
    uint8_t enabled;
    uint8_t target_valid;
    uint8_t observed_valid;
    uint8_t sample_seen;
    uint8_t manual_suspended;
    uint8_t epoch_invalidated;
    uint8_t at_limit;
    uint8_t pressure_inhibited;
    uint8_t pressure_limited;
    uint8_t shot_drive_ceiling_percent;  // UINT8_MAX until a crossing with an acknowledged drive.
    uint8_t pressure_release_seen;
    uint8_t ramp_complete;
    uint32_t last_pressure_sequence;
    uint32_t last_pressure_guard_sequence;
    uint16_t effective_pressure_limit_mbar;
    uint16_t estimated_opv_mbar;
    uint8_t state;
    uint8_t reason;
    uint16_t delay_ms;
    uint32_t last_sample_generation;
    uint32_t last_sample_epoch;
    uint32_t last_sample_sequence;
    uint64_t last_sample_us;
    uint64_t onset_us;
    uint64_t last_control_us;
    uint64_t ramp_complete_us;
    uint64_t learning_flow_since_us;
    uint64_t learning_flow_last_sample_us;
    uint64_t learning_qualified_us;
    uint8_t learning_qualified;
    uint8_t drive_before_limiting;
    float target_output_g;
    float target_time_s;
    float target_g_s;
    float base_percent;
    float output_percent;
    float observed_flow_g_s;
    float predicted_flow_g_s;
    float target_drive_percent;
    coffee_pump_flow_error_t error;
    int16_t flow_error_percent;  // Applied actual/model flow correction; +10 = 1.10x.
    coffee_pump_flow_settings_t settings;
} coffee_pump_flow_controller_t;

static inline float coffee_pump_flow_clamp(float value, float minimum,
                                           float maximum) {
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

static_assert(sizeof(coffee_pump_flow_controller_t) == 184, "Rust flow controller");
static_assert(offsetof(coffee_pump_flow_controller_t, last_sample_us) == 40, "Rust sample clock");
static_assert(offsetof(coffee_pump_flow_controller_t, error) == 136, "Rust flow error");
static_assert(offsetof(coffee_pump_flow_controller_t, settings) == 156, "Rust settings");

extern "C" {
bool coffee_pump_flow_handoff_observe(
    coffee_pump_flow_handoff_detector_t *detector,
    const coffee_pump_flow_settings_t *settings, float target_flow_g_s,
    uint64_t allowed_after_us, uint64_t now_us,
    uint32_t pressure_sequence, uint64_t pressure_received_us,
    int32_t pressure_mbar, bool pressure_fresh, bool sample_valid,
    bool flow_valid, uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t reported_flow_cg_s, uint64_t *handoff_us);
void coffee_pump_flow_settings_default(
    coffee_pump_flow_settings_t *settings);
bool coffee_pump_flow_settings_equal(
    const coffee_pump_flow_settings_t *left,
    const coffee_pump_flow_settings_t *right);
void coffee_pump_flow_reset_qualification(coffee_pump_flow_controller_t *flow);
bool coffee_pump_flow_controller_learning_prediction_allowed(
    const coffee_pump_flow_controller_t *flow, bool context_valid,
    uint64_t prediction_us);
void coffee_pump_flow_controller_learning_flow_observe(
    coffee_pump_flow_controller_t *flow, bool flow_valid,
    uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t reported_flow_cg_s, uint64_t now_us);
void coffee_pump_flow_controller_init(
    coffee_pump_flow_controller_t *flow);
void coffee_pump_flow_controller_begin_shot(
    coffee_pump_flow_controller_t *flow,
    const coffee_pump_flow_settings_t *settings, float target_output_g,
    float target_time_s, uint8_t base_percent);
void coffee_pump_flow_controller_disable(
    coffee_pump_flow_controller_t *flow);
void coffee_pump_flow_controller_suspend_manual(
    coffee_pump_flow_controller_t *flow, uint8_t current_percent);
void coffee_pump_flow_controller_handback(
    coffee_pump_flow_controller_t *flow, uint8_t current_percent,
    uint64_t handback_us = 0);
bool coffee_pump_flow_observe_scale(
    coffee_pump_flow_controller_t *flow, uint64_t &last_scale_us,
    uint32_t current_scale_epoch, uint32_t sample_scale_epoch,
    bool sample_valid, bool flow_valid, uint32_t sample_generation,
    uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t reported_flow_cg_s, uint64_t now_us);
bool coffee_pump_flow_controller_observe(
    coffee_pump_flow_controller_t *flow, bool shot_active,
    bool manual_override, uint8_t current_percent, bool /* onset_valid */,
    uint64_t /* onset_us */, uint32_t current_scale_epoch,
    uint32_t /* onset_scale_epoch */, uint32_t sample_scale_epoch,
    bool sample_valid, bool flow_valid,
    uint32_t sample_generation, uint32_t sample_sequence,
    uint64_t sample_received_us, int32_t reported_flow_cg_s,
    uint64_t now_us, uint8_t *requested_percent,
    uint32_t /* shot_scale_epoch */ = 0U, bool pressure_fresh = true,
    int32_t filtered_pressure_mbar = 0,
    const coffee_pump_flow_model_t *model = nullptr,
    uint32_t pressure_sequence = 0U,
    uint64_t pressure_received_us = 0U,
    bool ramp_complete = false, bool accepted_valid = false,
    uint8_t accepted_percent = 0U,
    bool normal_flow_allowed = true, uint64_t handoff_us = 0U);
}

// Keep the established test/helper signature as a defaults-backed wrapper.
static inline void coffee_pump_flow_controller_begin_shot(
    coffee_pump_flow_controller_t *flow, bool enabled, uint16_t delay_ms,
    float target_output_g, float target_time_s, uint8_t base_percent) {
    coffee_pump_flow_settings_t settings = {};
    coffee_pump_flow_settings_default(&settings);
    settings.enabled = enabled ? 1U : 0U;
    settings.delay_ms = delay_ms;
    coffee_pump_flow_controller_begin_shot(flow, &settings,
        target_output_g, target_time_s, base_percent);
}

#endif
