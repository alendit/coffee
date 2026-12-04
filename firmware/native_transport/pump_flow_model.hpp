#ifndef COFFEE_PUMP_FLOW_MODEL_HPP
#define COFFEE_PUMP_FLOW_MODEL_HPP

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pump_strength_status.h"

static const uint8_t COFFEE_PUMP_FLOW_HISTORY_CAPACITY = 64U;
static const uint8_t COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY = 96U;
static const uint64_t COFFEE_PUMP_FLOW_HISTORY_SAMPLE_US = 100000ULL;
static const uint64_t COFFEE_PUMP_FLOW_LEARN_SAMPLE_US = 500000ULL;
static const uint64_t COFFEE_PUMP_FLOW_MAX_DELAY_US = 5000000ULL;
static const uint64_t COFFEE_PUMP_FLOW_LEARN_SOURCE_WARMUP_US = 5000000ULL;
static const uint64_t COFFEE_PUMP_FLOW_SCALE_AVERAGING_LEAD_US = 500000ULL;
static const uint64_t COFFEE_PUMP_FLOW_HISTORY_GAP_US = 300000ULL;
static const uint64_t COFFEE_PUMP_FLOW_HISTORY_HOLD_US = 150000ULL;
static const int32_t COFFEE_PUMP_FLOW_OPV_BACKOFF_MBAR = 500;
static const float COFFEE_PUMP_FLOW_MIN_LEARN_FLOW_G_S = 0.05f;

static inline float coffee_pump_flow_model_clamp(float value, float minimum,
                                                 float maximum) {
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

typedef struct {
    uint64_t at_us;
    float free_flow_g_s;
    int32_t pressure_mbar;
} coffee_pump_flow_prediction_sample_t;

typedef struct {
    uint64_t at_us;
    int32_t pressure_mbar;
    uint8_t ramp_eligible;
    uint8_t blocked;
} coffee_pump_flow_pressure_sample_t;

typedef struct {
    coffee_pump_flow_prediction_sample_t history[
        COFFEE_PUMP_FLOW_HISTORY_CAPACITY];
    coffee_pump_flow_pressure_sample_t pressure_history[
        COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY];
    coffee_pump_flow_learning_state_t candidate;
    coffee_pump_flow_shot_fit_t shot_fit;
    uint8_t history_next;
    uint8_t history_count;
    uint8_t pressure_history_next;
    uint8_t pressure_history_count;
    uint64_t last_history_us;
    uint64_t last_pressure_event_us;
    uint64_t last_observation_us;
    uint64_t last_learning_update_us;
    uint32_t last_scale_sequence;
    uint32_t last_pressure_sequence;
    uint32_t scale_generation;
    uint32_t scale_epoch;
    uint32_t settings_revision;
    uint8_t updated_this_shot;
    uint8_t valid;
} coffee_pump_flow_learner_t;

/* Shot-local estimate of log(actual flow / frozen model flow). */
typedef struct {
    float log_ratio;
    float variance;
    uint64_t received_us;
} coffee_pump_flow_error_t;

typedef struct {
    uint8_t complete;
    uint64_t complete_us;
} coffee_pump_flow_handoff_detector_t;

static inline void coffee_pump_flow_handoff_reset(
    coffee_pump_flow_handoff_detector_t *detector) {
    if (detector != nullptr) memset(detector, 0, sizeof(*detector));
}

static inline bool coffee_pump_flow_model_valid(
    const coffee_pump_flow_model_t *model) {
    return model != nullptr && model->flow_valid <= 1U &&
        model->pressure_valid <= 1U && model->flow_valid &&
        model->pressure_valid;
}

static inline uint8_t coffee_pump_flow_model_zero_flow_drive(
    const coffee_pump_flow_model_t &model) {
    if (!model.flow_valid) return 0;
    uint8_t index = 0;
    while (index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS &&
           model.flow_cg_s[index] == 0U) ++index;
    return index * 10U;
}

static inline float coffee_pump_flow_model_flow_at(
    const coffee_pump_flow_model_t *model, float drive_percent) {
    if (model == nullptr || !model->flow_valid ||
        !isfinite(drive_percent)) return NAN;
    const float drive = coffee_pump_flow_model_clamp(drive_percent, 0.0f,
                                                      100.0f);
    if (drive <= 0.0f) return 0.0f;
    uint16_t previous_cg_s = 0U;
    float previous_drive = 0.0f;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        const float point_drive = static_cast<float>((index + 1U) * 10U);
        const uint16_t measured = model->flow_cg_s[index];
        const uint16_t envelope_cg_s = measured > previous_cg_s ?
            measured : previous_cg_s;
        if (drive <= point_drive) {
            const float fraction = (drive - previous_drive) /
                (point_drive - previous_drive);
            return (static_cast<float>(previous_cg_s) +
                fraction * static_cast<float>(envelope_cg_s - previous_cg_s)) /
                100.0f;
        }
        previous_drive = point_drive;
        previous_cg_s = envelope_cg_s;
    }
    return static_cast<float>(previous_cg_s) / 100.0f;
}

static inline float coffee_pump_flow_model_pressure_drive(
    const coffee_pump_flow_model_t *model, float pressure_mbar) {
    if (model == nullptr || !model->pressure_valid ||
        !isfinite(pressure_mbar)) return NAN;
    const float pressure = pressure_mbar < 0.0f ? 0.0f : pressure_mbar;
    if (pressure <= 0.0f) return 0.0f;
    uint16_t previous_mbar = 0U;
    float previous_drive = 0.0f;
    float highest_pressure_drive = 0.0f;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        const float point_drive = static_cast<float>((index + 1U) * 10U);
        const uint16_t measured = model->pressure_mbar[index];
        const uint16_t envelope_mbar = measured > previous_mbar ?
            measured : previous_mbar;
        if (envelope_mbar > previous_mbar)
            highest_pressure_drive = point_drive;
        if (static_cast<float>(envelope_mbar) >= pressure) {
            if (envelope_mbar == previous_mbar) return previous_drive;
            const float fraction = (pressure -
                static_cast<float>(previous_mbar)) /
                static_cast<float>(envelope_mbar - previous_mbar);
            return previous_drive + fraction * (point_drive - previous_drive);
        }
        previous_drive = point_drive;
        previous_mbar = envelope_mbar;
    }
    return highest_pressure_drive;
}

static inline float coffee_pump_flow_model_inverse_flow(
    const coffee_pump_flow_model_t *model, float flow_g_s) {
    if (model == nullptr || !model->flow_valid || !isfinite(flow_g_s))
        return NAN;
    const float target = flow_g_s < 0.0f ? 0.0f : flow_g_s;
    if (target <= 0.0f) return 0.0f;
    uint16_t previous_cg_s = 0U;
    float previous_drive = 0.0f;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        const float point_drive = static_cast<float>((index + 1U) * 10U);
        const uint16_t measured = model->flow_cg_s[index];
        const uint16_t envelope_cg_s = measured > previous_cg_s ?
            measured : previous_cg_s;
        const float point_flow = static_cast<float>(envelope_cg_s) / 100.0f;
        if (point_flow >= target) {
            const float previous_flow = static_cast<float>(previous_cg_s) /
                100.0f;
            if (point_flow <= previous_flow) return previous_drive;
            const float fraction = (target - previous_flow) /
                (point_flow - previous_flow);
            return previous_drive + fraction * (point_drive - previous_drive);
        }
        previous_drive = point_drive;
        previous_cg_s = envelope_cg_s;
    }
    return 100.0f;
}

static inline float coffee_pump_flow_model_max_flow(
    const coffee_pump_flow_model_t *model) {
    if (model == nullptr || !model->flow_valid) return NAN;
    return coffee_pump_flow_model_flow_at(model, 100.0f);
}

static inline float coffee_pump_flow_model_predict(
    const coffee_pump_flow_model_t *model, float drive_percent,
    float pressure_mbar, float drive_exponent,
    float pressure_coefficient_per_bar) {
    if (!coffee_pump_flow_model_valid(model)) return NAN;
    if (!isfinite(drive_exponent) || drive_exponent < 0.1f ||
        drive_exponent > 10.0f ||
        !isfinite(pressure_coefficient_per_bar) ||
        pressure_coefficient_per_bar < 0.0f ||
        pressure_coefficient_per_bar > 2.0f || !isfinite(pressure_mbar))
        return NAN;
    const float free_flow = coffee_pump_flow_model_flow_at(model, drive_percent);
    const float maximum = coffee_pump_flow_model_max_flow(model);
    if (!isfinite(free_flow) || !isfinite(maximum) || maximum <= 0.0f)
        return NAN;
    if (free_flow <= 0.0f) return 0.0f;
    const float pressure_bar = fmaxf(pressure_mbar, 0.0f) / 1000.0f;
    return maximum * powf(fminf(free_flow / maximum, 1.0f), drive_exponent) *
        expf(-pressure_coefficient_per_bar * pressure_bar);
}

static inline float coffee_pump_flow_model_target_drive(
    const coffee_pump_flow_model_t *model, float target_flow_g_s,
    float pressure_mbar, float drive_exponent,
    float pressure_coefficient_per_bar) {
    if (!coffee_pump_flow_model_valid(model) || !isfinite(target_flow_g_s) ||
        !isfinite(pressure_mbar) || !isfinite(drive_exponent) ||
        drive_exponent < 0.1f || drive_exponent > 10.0f ||
        !isfinite(pressure_coefficient_per_bar) ||
        pressure_coefficient_per_bar < 0.0f ||
        pressure_coefficient_per_bar > 2.0f) return NAN;
    if (target_flow_g_s <= 0.0f) return 0.0f;
    const float maximum = coffee_pump_flow_model_max_flow(model);
    if (!isfinite(maximum) || maximum <= 0.0f) return NAN;
    const float pressure_bar = fmaxf(pressure_mbar, 0.0f) / 1000.0f;
    const float pressure_factor =
        expf(-pressure_coefficient_per_bar * pressure_bar);
    const float achievable_maximum = maximum * pressure_factor;
    if (achievable_maximum <= 0.0f) return 100.0f;
    const float normalized_target = target_flow_g_s / achievable_maximum;
    if (normalized_target >= 1.0f) return 100.0f;
    const float required_free_flow = maximum *
        powf(fmaxf(0.0f, normalized_target), 1.0f / drive_exponent);
    return coffee_pump_flow_model_inverse_flow(model, required_free_flow);
}

static inline int32_t coffee_pump_flow_model_estimated_opv_mbar(
    const coffee_pump_flow_model_t *model) {
    if (model == nullptr || !model->pressure_valid) return 0;
    uint16_t highest = 0U;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        if (model->pressure_mbar[index] > highest)
            highest = model->pressure_mbar[index];
    }
    if (highest == 0U) return 0;
    return static_cast<int32_t>(highest);
}

static inline int32_t coffee_pump_flow_model_effective_pressure_limit_mbar(
    const coffee_pump_flow_model_t *model, uint16_t configured_max_mbar) {
    const int32_t measured_ceiling =
        coffee_pump_flow_model_estimated_opv_mbar(model);
    if (measured_ceiling <= 0) return configured_max_mbar;
    int32_t effective_ceiling = measured_ceiling;
    uint8_t top_points = 0U;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        if (model->pressure_mbar[index] + 100U >=
                static_cast<uint16_t>(measured_ceiling)) ++top_points;
        else top_points = 0U;
    }
    if (top_points >= 2U)
        effective_ceiling -= COFFEE_PUMP_FLOW_OPV_BACKOFF_MBAR;
    if (effective_ceiling > configured_max_mbar)
        effective_ceiling = configured_max_mbar;
    return effective_ceiling > 0 ? effective_ceiling : 1;
}

static inline void coffee_pump_flow_learning_state_default(
    const coffee_pump_flow_settings_t *settings,
    coffee_pump_flow_learning_state_t *learning) {
    if (settings == nullptr || learning == nullptr) return;
    memset(learning, 0, sizeof(*learning));
    learning->valid = 1U;
    learning->delay_ms = settings->delay_ms;
    learning->mean_drive_exponent = settings->drive_exponent;
    learning->mean_pressure_coefficient_per_bar =
        settings->pressure_coefficient_per_bar;
    learning->covariance_nn = 4.0f;
    learning->covariance_kk = 0.25f;
}

static inline void coffee_pump_flow_learner_reset(
    coffee_pump_flow_learner_t *learner, uint32_t settings_revision,
    uint32_t scale_generation, uint32_t scale_epoch,
    const coffee_pump_flow_learning_state_t *initial_learning,
    const coffee_pump_flow_settings_t *settings) {
    if (learner == nullptr) return;
    memset(learner, 0, sizeof(*learner));
    if (coffee_pump_flow_learning_state_valid(initial_learning))
        learner->candidate = *initial_learning;
    else
        coffee_pump_flow_learning_state_default(settings,
                                                &learner->candidate);
    learner->settings_revision = settings_revision;
    learner->scale_generation = scale_generation;
    learner->scale_epoch = scale_epoch;
    learner->valid = 1U;
}

static __attribute__((noinline)) void coffee_pump_flow_learner_clear_history(
    coffee_pump_flow_learner_t *learner, uint32_t settings_revision,
    uint32_t scale_generation, uint32_t scale_epoch) {
    if (learner == nullptr) return;
    // Only invalidate history. The candidate and per-shot QR statistics stay
    // in their owner; copying them around a whole-learner memset used 688 B
    // of nested stack on the 4 KiB telemetry task.
    learner->history_next = 0U;
    learner->history_count = 0U;
    learner->pressure_history_next = 0U;
    learner->pressure_history_count = 0U;
    learner->last_history_us = 0U;
    learner->last_pressure_event_us = 0U;
    learner->last_observation_us = 0U;
    learner->last_learning_update_us = 0U;
    learner->last_scale_sequence = 0U;
    learner->last_pressure_sequence = 0U;
    learner->settings_revision = settings_revision;
    learner->scale_generation = scale_generation;
    learner->scale_epoch = scale_epoch;
    learner->valid = 1U;
}

static inline bool coffee_pump_flow_history_at(
    const coffee_pump_flow_learner_t *learner, uint64_t at_us,
    float *free_flow_g_s, float *pressure_mbar);

static inline bool coffee_pump_flow_pressure_at(
    const coffee_pump_flow_learner_t *learner, uint64_t at_us,
    float *pressure_mbar) {
    if (learner == nullptr || pressure_mbar == nullptr ||
        learner->pressure_history_count == 0U) return false;
    const coffee_pump_flow_pressure_sample_t *before = nullptr;
    const coffee_pump_flow_pressure_sample_t *after = nullptr;
    for (uint8_t offset = 0; offset < learner->pressure_history_count;
         ++offset) {
        const uint8_t index = static_cast<uint8_t>(
            (learner->pressure_history_next +
             COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY -
             learner->pressure_history_count + offset) %
            COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY);
        const coffee_pump_flow_pressure_sample_t *sample =
            &learner->pressure_history[index];
        if (sample->at_us <= at_us) before = sample;
        if (sample->at_us >= at_us) {
            after = sample;
            break;
        }
    }
    if (before == nullptr) return false;
    if (after == nullptr) {
        if (at_us < before->at_us ||
            at_us - before->at_us > COFFEE_PUMP_FLOW_HISTORY_HOLD_US)
            return false;
        *pressure_mbar = static_cast<float>(before->pressure_mbar);
        return true;
    }
    if (before == after || before->at_us == after->at_us) {
        *pressure_mbar = static_cast<float>(before->pressure_mbar);
        return true;
    }
    const uint64_t span = after->at_us - before->at_us;
    if (span > COFFEE_PUMP_FLOW_HISTORY_GAP_US) return false;
    const float fraction = static_cast<float>(at_us - before->at_us) /
        static_cast<float>(span);
    *pressure_mbar = static_cast<float>(before->pressure_mbar) + fraction *
        static_cast<float>(after->pressure_mbar - before->pressure_mbar);
    return true;
}

static inline bool coffee_pump_flow_pressure_brackets_eligible(
    const coffee_pump_flow_learner_t *learner, uint64_t at_us) {
    if (learner == nullptr || learner->pressure_history_count == 0U)
        return false;
    const coffee_pump_flow_pressure_sample_t *before = nullptr;
    const coffee_pump_flow_pressure_sample_t *after = nullptr;
    for (uint8_t offset = 0; offset < learner->pressure_history_count;
         ++offset) {
        const uint8_t index = static_cast<uint8_t>(
            (learner->pressure_history_next +
             COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY -
             learner->pressure_history_count + offset) %
            COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY);
        const coffee_pump_flow_pressure_sample_t *sample =
            &learner->pressure_history[index];
        if (sample->at_us <= at_us) before = sample;
        if (sample->at_us >= at_us) {
            after = sample;
            break;
        }
    }
    if (before == nullptr) return false;
    if (after == nullptr)
        return before->ramp_eligible && !before->blocked;
    return before->ramp_eligible && !before->blocked &&
        after->ramp_eligible && !after->blocked;
}

static inline bool coffee_pump_flow_pressure_window_clear(
    const coffee_pump_flow_learner_t *learner, uint64_t start_us,
    uint64_t end_us, int32_t opv_threshold_mbar) {
    if (learner == nullptr || start_us > end_us ||
        learner->pressure_history_count == 0U) return false;
    if (!coffee_pump_flow_pressure_brackets_eligible(learner, start_us) ||
        !coffee_pump_flow_pressure_brackets_eligible(learner, end_us))
        return false;
    float start_pressure = 0.0f;
    float end_pressure = 0.0f;
    if (!coffee_pump_flow_pressure_at(learner, start_us, &start_pressure) ||
        !coffee_pump_flow_pressure_at(learner, end_us, &end_pressure))
        return false;
    if (opv_threshold_mbar > 0 &&
        (start_pressure >= static_cast<float>(opv_threshold_mbar) ||
         end_pressure >= static_cast<float>(opv_threshold_mbar))) return false;

    const coffee_pump_flow_pressure_sample_t *previous = nullptr;
    for (uint8_t offset = 0; offset < learner->pressure_history_count;
         ++offset) {
        const uint8_t index = static_cast<uint8_t>(
            (learner->pressure_history_next +
             COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY -
             learner->pressure_history_count + offset) %
            COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY);
        const coffee_pump_flow_pressure_sample_t *sample =
            &learner->pressure_history[index];
        if (previous != nullptr && sample->at_us > start_us &&
            previous->at_us < end_us &&
            sample->at_us - previous->at_us >
                COFFEE_PUMP_FLOW_HISTORY_GAP_US) return false;
        previous = sample;
        if (sample->at_us < start_us || sample->at_us > end_us) continue;
        if (!sample->ramp_eligible || sample->blocked ||
            (opv_threshold_mbar > 0 &&
             sample->pressure_mbar >= opv_threshold_mbar)) return false;
    }
    return true;
}

static inline bool coffee_pump_flow_history_at(
    const coffee_pump_flow_learner_t *learner, uint64_t at_us,
    float *free_flow_g_s, float *pressure_mbar) {
    if (learner == nullptr || free_flow_g_s == nullptr ||
        pressure_mbar == nullptr ||
        learner->history_count == 0U) return false;
    const coffee_pump_flow_prediction_sample_t *before = nullptr;
    const coffee_pump_flow_prediction_sample_t *after = nullptr;
    for (uint8_t offset = 0; offset < learner->history_count; ++offset) {
        const uint8_t index = static_cast<uint8_t>(
            (learner->history_next + COFFEE_PUMP_FLOW_HISTORY_CAPACITY -
             learner->history_count + offset) %
            COFFEE_PUMP_FLOW_HISTORY_CAPACITY);
        const coffee_pump_flow_prediction_sample_t *sample =
            &learner->history[index];
        if (sample->at_us <= at_us) before = sample;
        if (sample->at_us >= at_us) {
            after = sample;
            break;
        }
    }
    if (before == nullptr) return false;
    if (after == nullptr) {
        if (at_us < before->at_us ||
            at_us - before->at_us > COFFEE_PUMP_FLOW_HISTORY_HOLD_US)
            return false;
        *free_flow_g_s = before->free_flow_g_s;
        return coffee_pump_flow_pressure_at(learner, at_us, pressure_mbar) &&
            coffee_pump_flow_pressure_window_clear(learner, before->at_us,
                at_us, 0);
    }
    if (before == after || before->at_us == after->at_us) {
        *free_flow_g_s = before->free_flow_g_s;
        *pressure_mbar = static_cast<float>(before->pressure_mbar);
        return coffee_pump_flow_pressure_window_clear(learner, at_us, at_us, 0);
    }
    const uint64_t span = after->at_us - before->at_us;
    if (span > COFFEE_PUMP_FLOW_HISTORY_GAP_US ||
        !coffee_pump_flow_pressure_window_clear(learner, before->at_us,
            after->at_us, 0)) return false;
    const float fraction = static_cast<float>(at_us - before->at_us) /
        static_cast<float>(span);
    *free_flow_g_s = before->free_flow_g_s + fraction *
        (after->free_flow_g_s - before->free_flow_g_s);
    *pressure_mbar = static_cast<float>(before->pressure_mbar) + fraction *
        static_cast<float>(after->pressure_mbar - before->pressure_mbar);
    return true;
}

static inline bool coffee_pump_flow_error_observe(
    coffee_pump_flow_error_t *error, const coffee_pump_flow_learner_t *history,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_learning_state_t *prior,
    float observed_g_s, uint64_t received_us, uint64_t minimum_source_us,
    int32_t opv_threshold_mbar) {
    if (error == nullptr || settings == nullptr ||
        !isfinite(observed_g_s) || observed_g_s <= COFFEE_PUMP_FLOW_MIN_LEARN_FLOW_G_S ||
        observed_g_s > 10.0f || received_us == 0U ||
        (error->received_us != 0U && (received_us <= error->received_us ||
         received_us - error->received_us < COFFEE_PUMP_FLOW_LEARN_SAMPLE_US)))
        return false;
    const uint64_t delay_us = static_cast<uint64_t>(settings->delay_ms) * 1000ULL;
    if (received_us < delay_us) return false;
    const uint64_t source_us = received_us - delay_us;
    if (source_us < minimum_source_us ||
        source_us < COFFEE_PUMP_FLOW_SCALE_AVERAGING_LEAD_US ||
        !coffee_pump_flow_pressure_window_clear(history,
            source_us - COFFEE_PUMP_FLOW_SCALE_AVERAGING_LEAD_US,
            received_us, opv_threshold_mbar)) return false;
    float free_flow = 0.0f, pressure_mbar = 0.0f;
    if (!coffee_pump_flow_history_at(history, source_us, &free_flow,
            &pressure_mbar) || free_flow <= 0.0f) return false;
    const float maximum = coffee_pump_flow_model_max_flow(model);
    if (!isfinite(maximum) || maximum <= 0.0f) return false;
    const float x = logf(free_flow / maximum), z = -pressure_mbar / 1000.0f;
    const float observation = logf(observed_g_s / maximum) -
        (settings->drive_exponent * x + settings->pressure_coefficient_per_bar * z);
    const float noise = settings->log_flow_observation_noise_sd *
        settings->log_flow_observation_noise_sd;
    // Allow 15% initial model mismatch and 5%/sqrt(second) state drift.
    // Coefficient covariance alone cannot describe unmodelled shot effects.
    float variance = 0.15f * 0.15f;
    if (error->received_us == 0U) {
        if (prior != nullptr && prior->valid)
            variance += fmaxf(0.0f, x*x*prior->covariance_nn +
                2.0f*x*z*prior->covariance_nk + z*z*prior->covariance_kk);
    } else {
        variance = error->variance + 0.05f * 0.05f *
            (static_cast<float>(received_us - error->received_us) / 1000000.0f);
    }
    if (!isfinite(observation) || !isfinite(variance) ||
        !isfinite(noise) || variance <= 0.0f || noise <= 0.0f) return false;
    const float gain = variance / (variance + noise);
    error->log_ratio += gain * (observation - error->log_ratio);
    error->variance = (noise / (variance + noise)) * variance;
    error->received_us = received_us;
    return true;
}

static inline bool coffee_pump_flow_learner_record_prediction(
    coffee_pump_flow_learner_t *learner, float free_flow_g_s,
    int32_t pressure_mbar,
    uint64_t pressure_received_us, uint32_t pressure_sequence,
    uint32_t settings_revision, uint32_t scale_generation,
    uint32_t scale_epoch, bool context_valid, bool ramp_complete,
    bool excluded_from_learning) {
    if (learner == nullptr) return false;
    if (!context_valid || pressure_received_us == 0U ||
        !isfinite(free_flow_g_s) || free_flow_g_s < 0.0f || pressure_mbar < 0) {
        coffee_pump_flow_learner_clear_history(learner, settings_revision,
                                               scale_generation, scale_epoch);
        return false;
    }
    const bool same_context = learner->valid &&
        learner->settings_revision == settings_revision &&
        learner->scale_generation == scale_generation &&
        learner->scale_epoch == scale_epoch;
    if (same_context && ((pressure_sequence != 0U &&
            pressure_sequence == learner->last_pressure_sequence) ||
            pressure_received_us == learner->last_pressure_event_us)) return false;
    if (!same_context ||
        (learner->last_pressure_event_us != 0U &&
         (pressure_received_us <= learner->last_pressure_event_us ||
          pressure_received_us - learner->last_pressure_event_us > 500000ULL))) {
        coffee_pump_flow_learner_clear_history(learner, settings_revision,
                                               scale_generation, scale_epoch);
    }
    if (pressure_sequence != 0U &&
        pressure_sequence == learner->last_pressure_sequence) return false;
    if (pressure_sequence != 0U)
        learner->last_pressure_sequence = pressure_sequence;
    learner->last_pressure_event_us = pressure_received_us;
    coffee_pump_flow_pressure_sample_t &pressure_slot =
        learner->pressure_history[learner->pressure_history_next];
    pressure_slot.at_us = pressure_received_us;
    pressure_slot.pressure_mbar = pressure_mbar;
    pressure_slot.ramp_eligible = ramp_complete ? 1U : 0U;
    pressure_slot.blocked = excluded_from_learning ? 1U : 0U;
    learner->pressure_history_next = static_cast<uint8_t>(
        (learner->pressure_history_next +
         1U) % COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY);
    if (learner->pressure_history_count <
            COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY)
        ++learner->pressure_history_count;
    if (!ramp_complete || excluded_from_learning) return false;
    if (learner->last_history_us != 0U &&
        pressure_received_us - learner->last_history_us <
            COFFEE_PUMP_FLOW_HISTORY_SAMPLE_US) return false;
    coffee_pump_flow_prediction_sample_t &slot =
        learner->history[learner->history_next];
    slot.at_us = pressure_received_us;
    slot.free_flow_g_s = free_flow_g_s;
    slot.pressure_mbar = pressure_mbar;
    learner->history_next = static_cast<uint8_t>(
        (learner->history_next + 1U) % COFFEE_PUMP_FLOW_HISTORY_CAPACITY);
    if (learner->history_count < COFFEE_PUMP_FLOW_HISTORY_CAPACITY)
        ++learner->history_count;
    learner->last_history_us = pressure_received_us;
    return true;
}

static inline bool coffee_pump_flow_learner_update(
    coffee_pump_flow_learner_t *learner,
    const coffee_pump_flow_settings_t *settings,
    float observed_flow_g_s, uint64_t sample_received_us,
    uint64_t minimum_source_us, int32_t opv_threshold_mbar,
    float maximum_flow_g_s,
    uint32_t settings_revision,
    uint32_t scale_generation, uint32_t scale_epoch,
    uint32_t scale_sequence, bool sample_valid, bool manual_override) {
    if (learner == nullptr || settings == nullptr ||
        !coffee_pump_flow_settings_valid(settings)) return false;
    if (!sample_valid || manual_override || sample_received_us == 0U ||
        scale_sequence == 0U || !isfinite(observed_flow_g_s) ||
        observed_flow_g_s < 0.0f || observed_flow_g_s > 10.0f) return false;
    if (!learner->valid || learner->settings_revision != settings_revision ||
        learner->scale_generation != scale_generation ||
        learner->scale_epoch != scale_epoch ||
        (learner->last_observation_us != 0U &&
         (sample_received_us <= learner->last_observation_us ||
          sample_received_us - learner->last_observation_us > 500000ULL))) {
        coffee_pump_flow_learner_clear_history(learner, settings_revision,
                                               scale_generation, scale_epoch);
    }
    if (scale_sequence == learner->last_scale_sequence) return false;
    learner->last_scale_sequence = scale_sequence;
    learner->last_observation_us = sample_received_us;
    if (observed_flow_g_s <= COFFEE_PUMP_FLOW_MIN_LEARN_FLOW_G_S ||
        !isfinite(maximum_flow_g_s) || maximum_flow_g_s <= 0.0f) return false;
    if (learner->last_learning_update_us != 0U &&
        (sample_received_us <= learner->last_learning_update_us ||
         sample_received_us - learner->last_learning_update_us <
             COFFEE_PUMP_FLOW_LEARN_SAMPLE_US)) return false;

    float delayed_x[COFFEE_PUMP_FLOW_DELAY_CANDIDATES] = {};
    float delayed_z[COFFEE_PUMP_FLOW_DELAY_CANDIDATES] = {};
    const float y = logf(observed_flow_g_s / maximum_flow_g_s);
    const float observation_variance =
        settings->log_flow_observation_noise_sd *
        settings->log_flow_observation_noise_sd;
    if (!isfinite(y) || !isfinite(observation_variance) ||
        observation_variance <= 0.0f) return false;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DELAY_CANDIDATES;
         ++index) {
        const uint64_t delay_us = static_cast<uint64_t>(index) * 250000ULL;
        if (sample_received_us < delay_us) return false;
        const uint64_t source_us = sample_received_us - delay_us;
        if (source_us < minimum_source_us ||
            source_us < COFFEE_PUMP_FLOW_SCALE_AVERAGING_LEAD_US) return false;
        const uint64_t window_start_us = source_us -
            COFFEE_PUMP_FLOW_SCALE_AVERAGING_LEAD_US;
        if (!coffee_pump_flow_pressure_window_clear(learner,
                window_start_us, sample_received_us, opv_threshold_mbar))
            return false;
        float free_flow = 0.0f;
        float pressure_mbar = 0.0f;
        if (!coffee_pump_flow_history_at(learner, source_us, &free_flow,
                &pressure_mbar) || free_flow <= 0.0f ||
            free_flow > maximum_flow_g_s || pressure_mbar < 0.0f) return false;
        delayed_x[index] = logf(free_flow / maximum_flow_g_s);
        delayed_z[index] = -pressure_mbar / 1000.0f;
        if (!isfinite(delayed_x[index]) || !isfinite(delayed_z[index]))
            return false;
    }

    // No fitting or parameter mutation on the shot path. Every delay uses the
    // same accepted observations; the post-shot owner jointly fits the window.
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DELAY_CANDIDATES; ++index) {
        float row[3] = {delayed_x[index], delayed_z[index], y};
        float *m = learner->shot_fit.moments[index];
        const uint8_t offsets[3] = {0, 3, 5};
        for (uint8_t column = 0; column < 3; ++column) {
            const uint8_t at = offsets[column];
            const float norm = hypotf(m[at], row[column]);
            if (norm == 0.0f) continue;
            const float cosine = m[at] / norm, sine = row[column] / norm;
            m[at] = norm;
            for (uint8_t next = column + 1; next < 3; ++next) {
                const uint8_t entry = at + next - column;
                const float previous = m[entry];
                m[entry] = cosine * previous + sine * row[next];
                row[next] = -sine * previous + cosine * row[next];
            }
        }
    }
    ++learner->shot_fit.observations;
    coffee_pump_flow_learning_state_t &posterior = learner->candidate;
    if (posterior.delay_observations < UINT32_MAX)
        ++posterior.delay_observations;
    if (posterior.independent_observations < UINT32_MAX)
        ++posterior.independent_observations;
    learner->last_learning_update_us = sample_received_us;
    learner->updated_this_shot = 1U;
    return true;
}

static inline bool coffee_pump_flow_learner_promote(
    const coffee_pump_flow_learner_t *learner,
    const coffee_pump_flow_settings_t *settings,
    coffee_pump_flow_learning_state_t *promoted) {
    if (learner == nullptr || settings == nullptr || promoted == nullptr ||
        !learner->updated_this_shot ||
        !coffee_pump_flow_learning_state_valid(&learner->candidate)) return false;
    *promoted = learner->candidate;
    if (promoted->completed_shots < UINT32_MAX) ++promoted->completed_shots;
    return coffee_pump_flow_learning_state_valid(promoted);
}
#endif
