#include "temperature_learning.h"

#include <math.h>
#include <float.h>
#include <string.h>

const char *coffee_thermal_fit_reason_name(uint8_t reason) {
    switch (reason) {
        case COFFEE_THERMAL_FIT_ACCEPTED: return "accepted";
        case COFFEE_THERMAL_FIT_INSUFFICIENT: return "insufficient_support";
        case COFFEE_THERMAL_FIT_MISSING_INPUT: return "missing_input";
        case COFFEE_THERMAL_FIT_FLAT_INPUT: return "flat_heater_input";
        case COFFEE_THERMAL_FIT_DEGENERATE: return "unidentifiable";
        case COFFEE_THERMAL_FIT_UNPHYSICAL: return "unphysical_fit";
        case COFFEE_THERMAL_FIT_MODE_PREEMPTED: return "mode_preempted";
        case COFFEE_THERMAL_FIT_STORAGE_ERROR: return "storage_error";
        case COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE:
            return "delay_unidentifiable_gain_updated";
        default: return "not_fitted";
    }
}

#define THERMAL_FIT_HEATER_TAU_S 18.4408f
#define THERMAL_FIT_WATER_DELAY_US 7344000ULL
#define THERMAL_FIT_WATER_TAU_S 19.6286f
#define THERMAL_FIT_CAPACITY_J_K 998.2186313f
#define THERMAL_FIT_IDLE_DUTY 0.0389380531f
#define THERMAL_FIT_INLET_C 22.0f

static void thermal_fit_push_history(
    coffee_temperature_model_fit_workspace_t *workspace, uint64_t at_us,
    float heater_duty, bool heater_valid, float water_g_s, bool water_valid) {
    uint16_t index;
    if (workspace->history_count < COFFEE_THERMAL_MODEL_FIT_HISTORY_SLOTS) {
        index = (uint16_t)((workspace->history_head +
            workspace->history_count) % COFFEE_THERMAL_MODEL_FIT_HISTORY_SLOTS);
        ++workspace->history_count;
    } else {
        index = workspace->history_head;
        workspace->history_head = (uint16_t)((workspace->history_head + 1U) %
            COFFEE_THERMAL_MODEL_FIT_HISTORY_SLOTS);
    }
    coffee_temperature_fit_history_slot_t *slot =
        &workspace->history[index];
    slot->at_us = at_us;
    slot->heater_duty = heater_duty;
    slot->water_g_s = water_g_s;
    slot->heater_valid = heater_valid ? 1U : 0U;
    slot->water_valid = water_valid ? 1U : 0U;
}

static bool thermal_fit_history_value(
    const coffee_temperature_model_fit_workspace_t *workspace,
    uint64_t at_us, bool heater, float *value) {
    if (workspace->history_count == 0 || value == NULL) return false;
    const coffee_temperature_fit_history_slot_t *first =
        &workspace->history[workspace->history_head];
    if (at_us <= first->at_us) {
        const bool valid = heater ? first->heater_valid : first->water_valid;
        *value = valid ? (heater ? first->heater_duty : first->water_g_s) : 0.0f;
        return valid;
    }
    const coffee_temperature_fit_history_slot_t *before = first;
    for (uint16_t offset = 1; offset < workspace->history_count; ++offset) {
        const coffee_temperature_fit_history_slot_t *after =
            &workspace->history[(workspace->history_head + offset) %
                COFFEE_THERMAL_MODEL_FIT_HISTORY_SLOTS];
        if (at_us <= after->at_us) {
            const bool before_valid = heater ? before->heater_valid :
                before->water_valid;
            const bool after_valid = heater ? after->heater_valid :
                after->water_valid;
            if (!before_valid || !after_valid ||
                after->at_us <= before->at_us) return false;
            const float first_value = heater ? before->heater_duty :
                before->water_g_s;
            const float second_value = heater ? after->heater_duty :
                after->water_g_s;
            const float fraction = (float)(at_us - before->at_us) /
                (float)(after->at_us - before->at_us);
            *value = first_value + (second_value - first_value) * fraction;
            return true;
        }
        before = after;
    }
    const bool valid = heater ? before->heater_valid : before->water_valid;
    if (valid) *value = heater ? before->heater_duty : before->water_g_s;
    return valid;
}

void coffee_temperature_model_fit_reset(
    coffee_temperature_model_fit_workspace_t *workspace,
    uint32_t heater_delay_ms, uint64_t request_us) {
    if (workspace == NULL) return;
    memset(workspace, 0, sizeof(*workspace));
    workspace->heater_delay_ms = heater_delay_ms;
    workspace->request_us = request_us;
}

void coffee_temperature_model_fit_observe(
    coffee_temperature_model_fit_workspace_t *workspace,
    uint64_t at_us, const coffee_shot_thermal_sample_t *sample) {
    if (workspace == NULL || sample == NULL || at_us == 0 ||
        (sample->phase != COFFEE_SHOT_THERMAL_PRE_CONTEXT &&
         sample->phase != COFFEE_SHOT_THERMAL_LOADING &&
         sample->phase != COFFEE_SHOT_THERMAL_EXTRACTION &&
         sample->phase != COFFEE_SHOT_THERMAL_RECOVERY)) return;
    if (workspace->last_record_us != 0 && at_us <= workspace->last_record_us) {
        workspace->invalid_time_order = 1U;
        return;
    }
    const uint64_t previous_record_us = workspace->last_record_us;
    workspace->last_record_us = at_us;
    const bool requested_heater_valid = sample->heater_request_valid &&
        sample->heater_owner_id != 0U &&
        sample->heater_request_permille >= 0 &&
        sample->heater_request_permille <= 1000;
    const bool actual_heater_valid = sample->heater_actual_valid &&
        sample->heater_actual_permille >= 0 &&
        sample->heater_actual_permille <= 1000;
    const bool heater_valid = requested_heater_valid || actual_heater_valid;
    const float heater_duty = requested_heater_valid ?
        (float)sample->heater_request_permille / 1000.0f :
        actual_heater_valid ?
            (float)sample->heater_actual_permille / 1000.0f : 0.0f;
    const bool water_valid = sample->water_load_valid &&
        sample->water_load_milli_g_s >= 0;
    const float water_g_s = water_valid ?
        (float)sample->water_load_milli_g_s / 1000.0f : 0.0f;
    const bool sensor_valid = sample->sensor_temperature_valid &&
        sample->display_offset_valid;
    const float temperature_c = sensor_valid ?
        (float)sample->sensor_temperature_milli_c / 1000.0f : 0.0f;
    if (sample->lost_before != 0U) workspace->missing_input = 1U;
    if (!heater_valid || !water_valid) workspace->missing_input = 1U;

    if (!workspace->heater_initialized && heater_valid) {
        workspace->heater_input_response = heater_duty;
        workspace->heater_initialized = 1U;
    } else if (workspace->heater_initialized && previous_record_us != 0U &&
               at_us > previous_record_us) {
        const uint64_t heater_delay_us =
            (uint64_t)workspace->heater_delay_ms * 1000ULL;
        const uint64_t heater_at = at_us > heater_delay_us ?
            at_us - heater_delay_us : 0U;
        float delayed_heater = heater_duty;
        if (!heater_valid || (workspace->heater_delay_ms != 0U &&
            !thermal_fit_history_value(workspace, heater_at, true,
                &delayed_heater))) {
            workspace->missing_input = 1U;
        } else {
            const float dt = (float)(at_us - previous_record_us) / 1000000.0f;
            const float heater_a = expf(-dt / THERMAL_FIT_HEATER_TAU_S);
            workspace->heater_input_response = heater_a *
                workspace->heater_input_response +
                (1.0f - heater_a) * delayed_heater;
        }
    }

    if (!workspace->water_initialized && water_valid) {
        /* The oldest request pre-context sample supplies the explicit initial
         * water-lag assumption; following samples replay its delayed history. */
        workspace->water_lag_g_s = water_g_s;
        workspace->water_initialized = 1U;
    } else if (workspace->water_initialized && previous_record_us != 0U &&
               at_us > previous_record_us) {
        const uint64_t water_at = at_us > THERMAL_FIT_WATER_DELAY_US ?
            at_us - THERMAL_FIT_WATER_DELAY_US : 0U;
        float delayed_water = 0.0f;
        if (!water_valid || !thermal_fit_history_value(workspace, water_at,
                false, &delayed_water)) {
            workspace->missing_input = 1U;
        } else {
            const float dt = (float)(at_us - previous_record_us) / 1000000.0f;
            const float water_a = expf(-dt / THERMAL_FIT_WATER_TAU_S);
            workspace->water_lag_g_s = water_a * workspace->water_lag_g_s +
                (1.0f - water_a) * delayed_water;
        }
    }

    if (!workspace->initialized && workspace->request_us != 0U &&
        at_us >= workspace->request_us && sensor_valid) {
        workspace->temperature_base_c = temperature_c;
        workspace->heater_initial_response = 1.0f;
        workspace->gain_basis = 0.0f;
        workspace->initial_heat_basis = 0.0f;
        workspace->previous_fit_us = at_us;
        workspace->initialized = 1U;
        thermal_fit_push_history(workspace, at_us, heater_duty,
            heater_valid, water_g_s, water_valid);
        return;
    }

    if (workspace->initialized && at_us > workspace->previous_fit_us) {
        if (!sensor_valid || !heater_valid || !water_valid) {
            workspace->missing_input = 1U;
        } else {
            const uint64_t dt_us = at_us - workspace->previous_fit_us;
            if (dt_us > 2000000ULL) {
                workspace->invalid_time_order = 1U;
            } else {
                const float dt = (float)dt_us / 1000000.0f;
                const float heater_a = expf(-dt / THERMAL_FIT_HEATER_TAU_S);
                const float cooling_a = expf(-4.18f /
                    THERMAL_FIT_CAPACITY_J_K *
                    workspace->water_lag_g_s * dt);
                workspace->heater_initial_response *= heater_a;
                workspace->temperature_base_c = THERMAL_FIT_INLET_C +
                    (workspace->temperature_base_c - THERMAL_FIT_INLET_C) *
                        cooling_a;
                workspace->gain_basis = workspace->gain_basis * cooling_a +
                    (workspace->heater_input_response -
                        THERMAL_FIT_IDLE_DUTY) * dt;
                workspace->initial_heat_basis =
                    workspace->initial_heat_basis * cooling_a +
                        workspace->heater_initial_response * dt;
                const double residual = temperature_c -
                    workspace->temperature_base_c;
                workspace->sum_aa += (double)workspace->gain_basis *
                    workspace->gain_basis;
                workspace->sum_ab += (double)workspace->gain_basis *
                    workspace->initial_heat_basis;
                workspace->sum_bb += (double)workspace->initial_heat_basis *
                    workspace->initial_heat_basis;
                workspace->sum_ay += (double)workspace->gain_basis * residual;
                workspace->sum_by +=
                    (double)workspace->initial_heat_basis * residual;
                workspace->sum_yy += residual * residual;
                ++workspace->support_count;
                ++workspace->sample_count;
            }
        }
        workspace->previous_fit_us = at_us;
    }
    thermal_fit_push_history(workspace, at_us, heater_duty,
        heater_valid, water_g_s, water_valid);
}

bool coffee_temperature_model_fit_finish(
    const coffee_temperature_model_fit_workspace_t *workspace,
    coffee_temperature_model_fit_t *fit) {
    if (workspace == NULL || fit == NULL) return false;
    fit->heater_delay_ms = workspace->heater_delay_ms;
    fit->delay_grid_index = workspace->heater_delay_ms / 1000U;
    fit->sample_count = workspace->sample_count;
    fit->support_count = workspace->support_count;
    fit->reason = workspace->invalid_time_order ?
        COFFEE_THERMAL_FIT_MISSING_INPUT :
        workspace->missing_input ? COFFEE_THERMAL_FIT_MISSING_INPUT :
        !workspace->initialized || workspace->sample_count <= 2U ?
            COFFEE_THERMAL_FIT_INSUFFICIENT :
            COFFEE_THERMAL_FIT_NONE;
    if (fit->reason != COFFEE_THERMAL_FIT_NONE) return false;
    const double count = workspace->sample_count;
    const double determinant = workspace->sum_aa * workspace->sum_bb -
        workspace->sum_ab * workspace->sum_ab;
    if (workspace->sum_aa <= 0.0 || workspace->sum_bb <= 0.0 ||
        determinant <= DBL_EPSILON * workspace->sum_aa *
            workspace->sum_bb * count) {
        fit->reason = COFFEE_THERMAL_FIT_DEGENERATE;
        return false;
    }
    double gain = (workspace->sum_ay * workspace->sum_bb -
        workspace->sum_by * workspace->sum_ab) / determinant;
    double initial_pending = (workspace->sum_by * workspace->sum_aa -
        workspace->sum_ay * workspace->sum_ab) / determinant;
    bool initial_state_constrained = false;
    if (!isfinite(gain) || !isfinite(initial_pending)) {
        fit->reason = COFFEE_THERMAL_FIT_UNPHYSICAL;
        return false;
    }
    double initial_heater_duty = gain > 0.0 ?
        initial_pending / gain : NAN;
    if (gain > 0.0 && (!isfinite(initial_heater_duty) ||
        initial_heater_duty < 0.0) && initial_pending <= 0.0) {
        /* Constrained least squares: the physical initial-duty boundary is
         * zero, so re-fit gain with that nuisance state fixed at zero. */
        gain = workspace->sum_ay / workspace->sum_aa;
        initial_pending = 0.0;
        initial_state_constrained = true;
    } else if (gain > 0.0 && (!isfinite(initial_heater_duty) ||
               initial_heater_duty > 1.0) && initial_pending > 0.0) {
        /* At the upper physical boundary, initial_pending == gain. */
        const double combined = workspace->sum_aa +
            2.0 * workspace->sum_ab + workspace->sum_bb;
        gain = (workspace->sum_ay + workspace->sum_by) / combined;
        initial_pending = gain;
        initial_state_constrained = true;
    }
    initial_heater_duty = gain > 0.0 ? initial_pending / gain : NAN;
    if (!isfinite(gain) || gain <= 0.0 ||
        gain > (double)UINT32_MAX / 1000000.0 ||
        !isfinite(initial_heater_duty) || initial_heater_duty < 0.0 ||
        initial_heater_duty > 1.0) {
        fit->reason = COFFEE_THERMAL_FIT_UNPHYSICAL;
        return false;
    }
    double residual_sum = workspace->sum_yy - 2.0 * gain * workspace->sum_ay -
        2.0 * initial_pending * workspace->sum_by +
        gain * gain * workspace->sum_aa +
        2.0 * gain * initial_pending * workspace->sum_ab +
        initial_pending * initial_pending * workspace->sum_bb;
    if (residual_sum < 0.0) residual_sum = 0.0;
    const double rmse = sqrt(residual_sum / count);
    if (!isfinite(rmse) || rmse > (double)INT32_MAX / 1000.0) {
        fit->reason = COFFEE_THERMAL_FIT_UNPHYSICAL;
        return false;
    }
    const double degrees_of_freedom = count -
        (initial_state_constrained ? 1.0 : 2.0);
    const double quantization_variance = 0.0005 * 0.0005 / 3.0;
    const double residual_variance = fmax(
        residual_sum / degrees_of_freedom, quantization_variance);
    const double gain_variance = residual_variance *
        (initial_state_constrained ? 1.0 / workspace->sum_aa :
            workspace->sum_bb / determinant);
    const double gain_standard_error = sqrt(gain_variance);
    if (!isfinite(gain_standard_error) ||
        gain <= 1.96 * gain_standard_error) {
        fit->reason = COFFEE_THERMAL_FIT_DEGENERATE;
        return false;
    }
    const double gain_micro = gain * 1000000.0;
    if (!isfinite(gain_micro) || gain_micro < 1.0 ||
        gain_micro > UINT32_MAX) {
        fit->reason = COFFEE_THERMAL_FIT_UNPHYSICAL;
        return false;
    }
    fit->heater_gain_micro_c_s = (uint32_t)llround(gain_micro);
    fit->rmse_milli_c = (int32_t)lrint(rmse * 1000.0);
    fit->reason = COFFEE_THERMAL_FIT_ACCEPTED;
    return true;
}
