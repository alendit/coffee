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

static inline bool coffee_pump_flow_handoff_observe(
    coffee_pump_flow_handoff_detector_t *detector,
    const coffee_pump_flow_settings_t *settings, float target_flow_g_s,
    uint64_t allowed_after_us, uint64_t now_us,
    uint32_t pressure_sequence, uint64_t pressure_received_us,
    int32_t pressure_mbar, bool pressure_fresh, bool sample_valid,
    bool flow_valid, uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t reported_flow_cg_s, uint64_t *handoff_us) {
    if (detector == nullptr || settings == nullptr) return false;
    if (detector->complete) {
        if (handoff_us != nullptr) *handoff_us = detector->complete_us;
        return true;
    }
    const bool pressure_trigger = pressure_fresh &&
        pressure_sequence != 0U && pressure_received_us != 0U &&
        pressure_received_us >= allowed_after_us &&
        pressure_received_us <= now_us &&
        now_us - pressure_received_us <= COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US &&
        pressure_mbar >= static_cast<int32_t>(settings->handoff_pressure_mbar);
    const bool scale_trigger = sample_valid && flow_valid &&
        sample_sequence != 0U && sample_received_us != 0U &&
        sample_received_us >= allowed_after_us && sample_received_us <= now_us &&
        now_us - sample_received_us <= COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US &&
        reported_flow_cg_s >= 0 &&
        reported_flow_cg_s <= COFFEE_PUMP_FLOW_MAX_REPORTED_CG_S &&
        isfinite(target_flow_g_s) && target_flow_g_s > 0.0f &&
        static_cast<float>(reported_flow_cg_s) / 100.0f >= target_flow_g_s;
    if (!pressure_trigger && !scale_trigger) return false;
    detector->complete = 1U;
    detector->complete_us = pressure_trigger &&
        (!scale_trigger || pressure_received_us <= sample_received_us) ?
        pressure_received_us : sample_received_us;
    if (handoff_us != nullptr) *handoff_us = detector->complete_us;
    return true;
}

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

static inline void coffee_pump_flow_settings_default(
    coffee_pump_flow_settings_t *settings) {
    if (settings == nullptr) return;
    memset(settings, 0, sizeof(*settings));
    settings->enabled = 1U;
    settings->delay_ms = 2750U;
    settings->drive_exponent = COFFEE_PUMP_FLOW_DEFAULT_DRIVE_EXPONENT;
    settings->pressure_coefficient_per_bar =
        COFFEE_PUMP_FLOW_DEFAULT_PRESSURE_COEFFICIENT_PER_BAR;
    settings->delay_learning_rate =
        COFFEE_PUMP_FLOW_DEFAULT_DELAY_LEARNING_RATE;
    settings->log_flow_observation_noise_sd =
        COFFEE_PUMP_FLOW_DEFAULT_LOG_FLOW_OBSERVATION_NOISE_SD;
    settings->learning_window_shots = 10U;
    settings->max_pressure_mbar = COFFEE_PUMP_FLOW_DEFAULT_MAX_PRESSURE_MBAR;
    settings->handoff_pressure_mbar = 4000U;
}

static inline bool coffee_pump_flow_settings_equal(
    const coffee_pump_flow_settings_t *left,
    const coffee_pump_flow_settings_t *right) {
    return left != nullptr && right != nullptr &&
        left->enabled == right->enabled && left->delay_ms == right->delay_ms &&
        left->drive_exponent == right->drive_exponent &&
        left->pressure_coefficient_per_bar ==
            right->pressure_coefficient_per_bar &&
        left->delay_learning_rate == right->delay_learning_rate &&
        left->log_flow_observation_noise_sd ==
            right->log_flow_observation_noise_sd &&
        left->learning_window_shots ==
            right->learning_window_shots &&
        left->max_pressure_mbar == right->max_pressure_mbar &&
        left->handoff_pressure_mbar == right->handoff_pressure_mbar;
}

static inline void coffee_pump_flow_reset_qualification(coffee_pump_flow_controller_t *flow) {
    flow->ramp_complete = 0U;
    flow->ramp_complete_us = 0U;
    flow->learning_flow_since_us = 0U;
    flow->learning_flow_last_sample_us = 0U;
    flow->learning_qualified_us = 0U;
    flow->learning_qualified = 0U;
}

static inline bool coffee_pump_flow_controller_learning_prediction_allowed(
    const coffee_pump_flow_controller_t *flow, bool context_valid,
    uint64_t prediction_us) {
    return flow != nullptr && context_valid && flow->ramp_complete &&
        flow->learning_qualified && flow->learning_qualified_us != 0U &&
        prediction_us >= flow->learning_qualified_us;
}

static inline void coffee_pump_flow_controller_learning_flow_observe(
    coffee_pump_flow_controller_t *flow, bool flow_valid,
    uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t reported_flow_cg_s, uint64_t now_us) {
    if (flow == nullptr || flow->learning_qualified) return;
    const bool fresh = flow_valid && sample_sequence != 0U &&
        sample_received_us != 0U && sample_received_us >= flow->ramp_complete_us &&
        sample_received_us <= now_us &&
        now_us - sample_received_us <= COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US &&
        reported_flow_cg_s >= 0 &&
        reported_flow_cg_s <= COFFEE_PUMP_FLOW_MAX_REPORTED_CG_S &&
        static_cast<float>(reported_flow_cg_s) / 100.0f >
            COFFEE_PUMP_FLOW_LEARNING_MIN_FLOW_G_S;
    if (!flow->ramp_complete || flow->ramp_complete_us == 0U || !fresh) {
        flow->learning_flow_since_us = 0U;
        flow->learning_flow_last_sample_us = 0U;
        return;
    }
    if (flow->learning_flow_last_sample_us == 0U) {
        flow->learning_flow_since_us = sample_received_us;
        flow->learning_flow_last_sample_us = sample_received_us;
        return;
    }
    if (sample_received_us <= flow->learning_flow_last_sample_us) {
        if (sample_received_us < flow->learning_flow_last_sample_us) {
            flow->learning_flow_since_us = 0U;
            flow->learning_flow_last_sample_us = 0U;
        }
        return;
    }
    if (sample_received_us - flow->learning_flow_last_sample_us >
            COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US ||
        sample_received_us < flow->learning_flow_since_us)
        flow->learning_flow_since_us = sample_received_us;
    flow->learning_flow_last_sample_us = sample_received_us;
    if (sample_received_us - flow->learning_flow_since_us >=
            COFFEE_PUMP_FLOW_LEARNING_QUALIFY_US) {
        flow->learning_qualified = 1U;
        flow->learning_qualified_us = sample_received_us;
    }
}

static inline void coffee_pump_flow_controller_init(
    coffee_pump_flow_controller_t *flow) {
    if (flow == nullptr) return;
    memset(flow, 0, sizeof(*flow));
    flow->shot_drive_ceiling_percent = UINT8_MAX;
    coffee_pump_flow_settings_default(&flow->settings);
    flow->enabled = 0U;
    flow->state = COFFEE_PUMP_FLOW_OFF;
    flow->reason = COFFEE_PUMP_FLOW_REASON_DISABLED;
}

static inline void coffee_pump_flow_controller_begin_shot(
    coffee_pump_flow_controller_t *flow,
    const coffee_pump_flow_settings_t *settings, float target_output_g,
    float target_time_s, uint8_t base_percent) {
    if (flow == nullptr) return;
    coffee_pump_flow_controller_init(flow);
    if (!coffee_pump_flow_settings_valid(settings)) {
        flow->state = COFFEE_PUMP_FLOW_INVALID_TARGET;
        flow->reason = COFFEE_PUMP_FLOW_REASON_INVALID_TARGET;
        return;
    }
    flow->settings = *settings;
    flow->enabled = settings->enabled;
    flow->delay_ms = settings->delay_ms;
    flow->target_output_g = target_output_g;
    flow->target_time_s = target_time_s;
    flow->base_percent = static_cast<float>(base_percent);
    flow->output_percent = flow->base_percent;
    flow->target_valid = isfinite(target_output_g) &&
        isfinite(target_time_s) && target_output_g > 0.0f &&
        target_time_s > 0.0f;
    if (flow->target_valid) {
        flow->target_g_s = target_output_g / target_time_s;
        flow->target_valid = isfinite(flow->target_g_s) &&
            flow->target_g_s > 0.0f;
    }
    flow->state = !flow->enabled ? COFFEE_PUMP_FLOW_OFF :
        flow->target_valid ? COFFEE_PUMP_FLOW_WAITING_FOR_ONSET :
        COFFEE_PUMP_FLOW_INVALID_TARGET;
    flow->reason = !flow->enabled ? COFFEE_PUMP_FLOW_REASON_DISABLED :
        flow->target_valid ? COFFEE_PUMP_FLOW_REASON_WAITING_FOR_ONSET :
        COFFEE_PUMP_FLOW_REASON_INVALID_TARGET;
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

static inline void coffee_pump_flow_controller_disable(
    coffee_pump_flow_controller_t *flow) {
    if (flow == nullptr) return;
    flow->enabled = 0U;
    flow->manual_suspended = 0U;
    flow->observed_valid = 0U;
    flow->at_limit = 0U;
    flow->pressure_inhibited = 0U;
    flow->state = COFFEE_PUMP_FLOW_OFF;
    flow->reason = COFFEE_PUMP_FLOW_REASON_DISABLED;
}

static inline void coffee_pump_flow_controller_suspend_manual(
    coffee_pump_flow_controller_t *flow, uint8_t current_percent) {
    if (flow == nullptr) return;
    flow->manual_suspended = 1U;
    flow->output_percent = static_cast<float>(current_percent);
    flow->observed_valid = 0U;
    flow->at_limit = 0U;
    flow->pressure_inhibited = 0U;
    flow->state = COFFEE_PUMP_FLOW_MANUAL_OVERRIDE;
    flow->reason = COFFEE_PUMP_FLOW_REASON_MANUAL_OVERRIDE;
}

static inline void coffee_pump_flow_controller_handback(
    coffee_pump_flow_controller_t *flow, uint8_t current_percent,
    uint64_t handback_us = 0) {
    if (flow == nullptr) return;
    flow->manual_suspended = 0U;
    flow->output_percent = static_cast<float>(current_percent);
    flow->observed_valid = 0U;
    flow->last_control_us = handback_us;
    flow->at_limit = 0U;
    flow->pressure_inhibited = 0U;
    flow->state = COFFEE_PUMP_FLOW_WAITING_FOR_FLOW;
    flow->reason = COFFEE_PUMP_FLOW_REASON_SCALE_FLOW_UNAVAILABLE;
}

// A stage timestamps its inlet estimate from pressure. Keep the scale clock
// independent so a newer pressure sample cannot suppress delayed scale data.
static inline bool coffee_pump_flow_observe_scale(
    coffee_pump_flow_controller_t *flow, uint64_t &last_scale_us,
    uint32_t current_scale_epoch, uint32_t sample_scale_epoch,
    bool sample_valid, bool flow_valid, uint32_t sample_generation,
    uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t reported_flow_cg_s, uint64_t now_us) {
    const bool current_sample = sample_valid && current_scale_epoch != 0U &&
        sample_scale_epoch == current_scale_epoch && sample_sequence != 0U &&
        sample_received_us != 0U && sample_received_us <= now_us &&
        now_us - sample_received_us <= COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US;
    flow->epoch_invalidated = sample_valid && !current_sample;
    if (flow->epoch_invalidated || (flow->sample_seen &&
            (sample_generation != flow->last_sample_generation || current_scale_epoch != flow->last_sample_epoch))) {
        flow->observed_valid = 0U;
        flow->error = {};
    }

    const bool scale_new = current_sample &&
        (!flow->sample_seen || sample_generation != flow->last_sample_generation ||
         (sample_sequence != flow->last_sample_sequence &&
          sample_received_us > last_scale_us));
    if (scale_new) {
        flow->sample_seen = 1U;
        flow->last_sample_generation = sample_generation;
        flow->last_sample_epoch = current_scale_epoch;
        flow->last_sample_sequence = sample_sequence;
        last_scale_us = sample_received_us;
        flow->observed_valid = flow_valid &&
            reported_flow_cg_s >= 0 &&
            reported_flow_cg_s <= COFFEE_PUMP_FLOW_MAX_REPORTED_CG_S;
        if (flow->observed_valid)
            flow->observed_flow_g_s =
                static_cast<float>(reported_flow_cg_s) / 100.0f;
    } else if (last_scale_us == 0U || now_us < last_scale_us ||
               now_us - last_scale_us >
                   COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US) {
        flow->observed_valid = 0U;
    }
    return scale_new;
}

static inline bool coffee_pump_flow_controller_observe(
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
    bool normal_flow_allowed = true, uint64_t handoff_us = 0U) {
    if (flow == nullptr || requested_percent == nullptr) return false;
    *requested_percent = current_percent;
    flow->at_limit = 0U;
    flow->flow_error_percent = 0;
    const bool handoff_just_completed = ramp_complete && !flow->ramp_complete;
    if (handoff_just_completed)
        flow->ramp_complete_us = handoff_us != 0U ? handoff_us :
            pressure_received_us != 0U ? pressure_received_us : sample_received_us;
    else if (!ramp_complete)
        coffee_pump_flow_reset_qualification(flow);
    flow->ramp_complete = ramp_complete ? 1U : 0U;
    const bool was_pressure_limited = flow->pressure_limited;
    const uint64_t pressure_at_us = pressure_received_us != 0U ?
        pressure_received_us : sample_received_us;
    const bool pressure_valid = pressure_fresh &&
        filtered_pressure_mbar >= 0 && pressure_at_us != 0U &&
        pressure_at_us <= now_us &&
        now_us - pressure_at_us <= COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US;
    if (!shot_active) {
        flow->pressure_limited = 0U;
        flow->shot_drive_ceiling_percent = UINT8_MAX;
    } else if (pressure_valid) {
        flow->estimated_opv_mbar = static_cast<uint16_t>(
            coffee_pump_flow_model_estimated_opv_mbar(model));
        flow->effective_pressure_limit_mbar = static_cast<uint16_t>(
            coffee_pump_flow_model_effective_pressure_limit_mbar(model,
                flow->settings.max_pressure_mbar));
        const bool pressure_sample_new = pressure_sequence == 0U ||
            pressure_sequence != flow->last_pressure_guard_sequence;
        if (pressure_sample_new) {
            flow->last_pressure_guard_sequence = pressure_sequence;
            const int32_t limit = flow->effective_pressure_limit_mbar;
            const int32_t trigger = limit > 200 ? limit - 200 : limit;
            const int32_t release = limit > 400 ? limit - 400 : 0;
            flow->pressure_limited = limit > 0 && (was_pressure_limited ?
                filtered_pressure_mbar > release : filtered_pressure_mbar >= trigger);
            if (flow->pressure_limited) {
                if (!was_pressure_limited) {
                    flow->drive_before_limiting = current_percent;
                    if (flow->shot_drive_ceiling_percent == UINT8_MAX && accepted_valid)
                        flow->shot_drive_ceiling_percent = accepted_percent;
                    flow->target_drive_percent = fminf(flow->output_percent,
                        flow->shot_drive_ceiling_percent);
                }
                float drive = fminf(current_percent, flow->target_drive_percent);
                if (accepted_valid) drive = fminf(drive, accepted_percent);
                if (model != nullptr && model->pressure_valid)
                    drive = fminf(drive, coffee_pump_flow_model_pressure_drive(model, trigger));
                flow->target_drive_percent = fmaxf(0.0f, drive - 1.0f);
            }
        }
    }
    flow->pressure_release_seen = shot_active && was_pressure_limited && !flow->pressure_limited;
    if (flow->pressure_release_seen &&
        !(manual_override || flow->manual_suspended)) {
        if (!normal_flow_allowed && current_percent != 0U) {
            *requested_percent = flow->drive_before_limiting;
            flow->output_percent = *requested_percent;
            flow->last_control_us = pressure_at_us;
        } else if (normal_flow_allowed && !ramp_complete) {
            *requested_percent = static_cast<uint8_t>(
                coffee_pump_flow_clamp(floorf(flow->base_percent + 0.5f),
                                       0.0f, 100.0f));
            flow->output_percent = flow->base_percent;
            flow->last_control_us = pressure_at_us;
        }
    }
    const float ceiling = flow->pressure_limited ? flow->target_drive_percent :
        flow->shot_drive_ceiling_percent;
    if (*requested_percent > ceiling) *requested_percent = static_cast<uint8_t>(lroundf(ceiling));
    flow->output_percent = fminf(flow->output_percent, ceiling);
    flow->pressure_inhibited = flow->pressure_limited;
    const bool pressure_guard_changed = *requested_percent != current_percent;
    if (flow->pressure_limited) {
        flow->state = COFFEE_PUMP_FLOW_TRACKING;
        flow->reason = COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING;
        flow->predicted_flow_g_s = NAN;
    }
    if (!normal_flow_allowed) {
        return pressure_guard_changed;
    }
    if (shot_active && flow->target_valid)
        coffee_pump_flow_controller_learning_flow_observe(flow,
            sample_valid && flow_valid, sample_sequence, sample_received_us,
            reported_flow_cg_s, now_us);
    if (!flow->enabled) {
        if (!flow->pressure_limited) {
            flow->state = COFFEE_PUMP_FLOW_OFF;
            flow->reason = COFFEE_PUMP_FLOW_REASON_DISABLED;
        }
        return pressure_guard_changed;
    }
    if (!shot_active) {
        flow->state = COFFEE_PUMP_FLOW_WAITING_FOR_SHOT;
        flow->reason = COFFEE_PUMP_FLOW_REASON_WAITING_FOR_SHOT;
        return pressure_guard_changed;
    }
    if (!flow->target_valid) {
        flow->state = flow->pressure_limited ? COFFEE_PUMP_FLOW_TRACKING :
            COFFEE_PUMP_FLOW_INVALID_TARGET;
        flow->reason = flow->pressure_limited ?
            COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING :
            COFFEE_PUMP_FLOW_REASON_INVALID_TARGET;
        return pressure_guard_changed;
    }
    if (manual_override || flow->manual_suspended) {
        flow->manual_suspended = 1U;
        if (!flow->pressure_limited)
            flow->output_percent = static_cast<float>(current_percent);
        flow->observed_valid = 0U;
        flow->state = flow->pressure_limited ? COFFEE_PUMP_FLOW_TRACKING :
            COFFEE_PUMP_FLOW_MANUAL_OVERRIDE;
        flow->reason = flow->pressure_limited ?
            COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING :
            COFFEE_PUMP_FLOW_REASON_MANUAL_OVERRIDE;
        return pressure_guard_changed;
    }
    coffee_pump_flow_observe_scale(flow, flow->last_sample_us,
        current_scale_epoch, sample_scale_epoch, sample_valid, flow_valid,
        sample_generation, sample_sequence, sample_received_us,
        reported_flow_cg_s, now_us);

    if (!pressure_valid) {
        flow->state = COFFEE_PUMP_FLOW_STALE;
        flow->reason = COFFEE_PUMP_FLOW_REASON_PRESSURE_STALE;
        return pressure_guard_changed;
    }
    if (!flow->pressure_limited && !coffee_pump_flow_model_valid(model)) {
        flow->state = COFFEE_PUMP_FLOW_CALIBRATION_MISSING;
        flow->reason = COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING;
        return pressure_guard_changed;
    }
    if (pressure_at_us == 0U) {
        flow->state = COFFEE_PUMP_FLOW_WAITING_FOR_DELAY;
        flow->reason = COFFEE_PUMP_FLOW_REASON_DELAY;
        return pressure_guard_changed;
    }
    const bool pressure_new = pressure_sequence == 0U ||
        pressure_sequence != flow->last_pressure_sequence;
    if (!pressure_new && !handoff_just_completed) return pressure_guard_changed;

    flow->last_pressure_sequence = pressure_sequence;
    if (flow->pressure_limited) {
        flow->last_control_us = pressure_at_us;
        return pressure_guard_changed;
    }
    if (!ramp_complete) {
        if (!flow->pressure_limited) {
            flow->state = COFFEE_PUMP_FLOW_RAMPING;
            flow->reason = COFFEE_PUMP_FLOW_REASON_NONE;
            flow->target_drive_percent = static_cast<float>(*requested_percent);
            flow->output_percent = static_cast<float>(*requested_percent);
            flow->predicted_flow_g_s = NAN;
            flow->last_control_us = pressure_at_us;
        }
        return pressure_guard_changed;
    }

    const float pressure = static_cast<float>(filtered_pressure_mbar);
    const float correction = flow->error.received_us != 0U ?
        expf(flow->error.log_ratio) : 1.0f;
    flow->predicted_flow_g_s = coffee_pump_flow_model_predict(model,
        static_cast<float>(current_percent), pressure,
        flow->settings.drive_exponent,
        flow->settings.pressure_coefficient_per_bar) * correction;
    float target_drive = coffee_pump_flow_model_target_drive(model,
        flow->target_g_s / correction, pressure, flow->settings.drive_exponent,
        flow->settings.pressure_coefficient_per_bar);
    flow->estimated_opv_mbar = static_cast<uint16_t>(
        coffee_pump_flow_model_estimated_opv_mbar(model));
    flow->effective_pressure_limit_mbar = static_cast<uint16_t>(
        coffee_pump_flow_model_effective_pressure_limit_mbar(model,
            flow->settings.max_pressure_mbar));
    if (!isfinite(flow->predicted_flow_g_s) || !isfinite(target_drive)) {
        flow->state = COFFEE_PUMP_FLOW_CALIBRATION_MISSING;
        flow->reason = COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING;
        return pressure_guard_changed;
    }
    flow->flow_error_percent = static_cast<int16_t>(floorf(
        coffee_pump_flow_clamp((correction - 1.0f) * 100.0f,
            -32768.0f, 32767.0f) + 0.5f));
    target_drive = fminf(target_drive, flow->shot_drive_ceiling_percent);
    flow->target_drive_percent = target_drive;
    flow->output_percent = coffee_pump_flow_clamp(target_drive, 0.0f, 100.0f);
    flow->last_control_us = pressure_at_us;
    if (handoff_just_completed && flow->last_control_us < flow->ramp_complete_us)
        flow->last_control_us = flow->ramp_complete_us;
    flow->at_limit = target_drive >= 99.999f ? 1U : 0U;
    const uint8_t next_percent = static_cast<uint8_t>(
        coffee_pump_flow_clamp(floorf(flow->output_percent + 0.5f),
                               0.0f, 100.0f));
    *requested_percent = next_percent;
    flow->state = COFFEE_PUMP_FLOW_TRACKING;
    flow->reason = flow->pressure_limited ?
        COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING :
        flow->at_limit ? COFFEE_PUMP_FLOW_REASON_POWER_BOUND :
        COFFEE_PUMP_FLOW_REASON_NONE;
    return next_percent != current_percent;
}

#endif
