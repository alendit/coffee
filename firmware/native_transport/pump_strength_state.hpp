#ifndef COFFEE_PUMP_STRENGTH_STATE_H
#define COFFEE_PUMP_STRENGTH_STATE_H

#include "coffee_text.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "shot_store.h"
#include "pump_strength_status.h"
#include "pump_flow_controller.hpp"
#include "preinfusion_controller.hpp"

typedef struct {
    uint32_t idle_generation;
    uint32_t desired_generation;
    uint32_t selected_recipe_revision;
    uint32_t pending_recipe_revision;
    uint32_t flow_revision;
    uint32_t flow_shot_revision;
    uint8_t worker_available;
    uint8_t shot_active;
    uint8_t selected_percent;
    uint8_t shot_recipe_percent;
    uint8_t pending_override;
    uint8_t pending_percent;
    uint8_t idle_request_valid;
    uint8_t idle_apply_pending;
    uint8_t active_override;
    uint8_t active_override_percent;
    uint8_t steam_mode;
    uint8_t brew_flush_override;
    uint8_t brew_flush_restore_percent;
    uint8_t set_ack_uncertain;
    uint8_t recovery_pending;
    uint8_t desired_valid;
    uint8_t desired_percent;
    uint8_t acknowledged_valid;
    uint8_t acknowledged_percent;
    uint8_t readiness;
    uint8_t frequency_valid;
    uint8_t frequency_hz;
    uint8_t calibration_ready;
    uint8_t reset_once;
    uint8_t interface_request_pending;
    uint8_t interface_request_active;
    uint8_t interface_request_mode;
    uint8_t interface_request_cancelled;
    uint8_t interface_switch_issued;
    uint32_t interface_request_idle_generation;
    uint8_t flow_enabled;
    uint16_t flow_delay_ms;
    coffee_pump_flow_settings_t flow_settings;
    uint8_t startup_calibration_state;
    uint8_t startup_calibration_valid;
    uint8_t startup_calibration_frequency_valid;
    uint8_t startup_calibration_frequency_hz;
    uint8_t startup_calibration_get_valid;
    uint8_t startup_calibration_get_percent;
    coffee_pump_flow_controller_t flow;
    coffee_preinfusion_controller_t preinfusion;
    char selected_recipe_id[COFFEE_SHOT_ID_BYTES];
    char pending_recipe_id[COFFEE_SHOT_ID_BYTES];
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char error[COFFEE_PUMP_STRENGTH_ERROR_BYTES];
    char startup_calibration_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES];
} coffee_pump_strength_state_t;

static inline void coffee_pump_preinfusion_snapshot(
        const coffee_preinfusion_controller_t *controller,
        coffee_shot_preinfusion_t *status) {
    memset(status, 0, sizeof(*status));
    status->has_bloom_start_us = controller->bloom_start_us != 0U;
    status->has_bloom_end_us = controller->bloom_end_us != 0U;
    status->has_normal_brew_start_us =
        controller->normal_brew_start_us != 0U;
    status->failure_reason = controller->failure_reason;
    status->stop_request_failed = controller->stop_request_failed;
    status->bloom_start_us = controller->bloom_start_us;
    status->bloom_end_us = controller->bloom_end_us;
    status->normal_brew_start_us = controller->normal_brew_start_us;
}

static inline void coffee_pump_strength_next_generation(uint32_t *generation) {
    if (generation == nullptr) return;
    ++*generation;
    if (*generation == 0) *generation = 1;
}

static inline bool coffee_pump_strength_copy_id(
    char destination[COFFEE_SHOT_ID_BYTES], const char *source) {
    if (destination == nullptr || source == nullptr || source[0] == '\0')
        return false;
    size_t length = 0;
    while (length < COFFEE_SHOT_ID_BYTES && source[length] != '\0') ++length;
    if (length == 0 || length >= COFFEE_SHOT_ID_BYTES) return false;
    memcpy(destination, source, length + 1);
    return true;
}

static inline bool coffee_pump_strength_frequency_plausible(uint32_t hz) {
    return hz >= 45U && hz <= 65U;
}

static inline bool coffee_pump_strength_startup_calibration_confirmed(
    const coffee_pump_strength_state_t *state) {
    return state != nullptr && state->startup_calibration_valid &&
        state->startup_calibration_frequency_valid &&
        coffee_pump_strength_frequency_plausible(
            state->startup_calibration_frequency_hz) &&
        state->startup_calibration_get_valid &&
        state->startup_calibration_get_percent == 0U;
}

static inline bool coffee_pump_strength_startup_retry_wait_required(
    uint64_t retry_at_us, uint64_t now_us) {
    return retry_at_us != 0 && retry_at_us > now_us;
}

static inline void coffee_pump_strength_set_error(
    coffee_pump_strength_state_t *state, const char *error) {
    if (state == nullptr) return;
    if (error == nullptr || error[0] == '\0') {
        // Error clears are common in shot-start state updates under s_lock.
        state->error[0] = '\0';
        return;
    }
    size_t length = 0;
    const size_t capacity = sizeof(state->error) - 1;
    while (length < capacity && error[length] != '\0') ++length;
    memcpy(state->error, error, length);
    state->error[length] = '\0';
}

static inline void coffee_pump_strength_init(
    coffee_pump_strength_state_t *state) {
    if (state == nullptr) return;
    memset(state, 0, sizeof(*state));
    state->idle_generation = 1;
    state->desired_generation = 1;
    state->selected_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    state->desired_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    state->desired_valid = 1;
    coffee_pump_flow_settings_default(&state->flow_settings);
    state->flow_enabled = state->flow_settings.enabled;
    state->flow_delay_ms = state->flow_settings.delay_ms;
    coffee_pump_flow_controller_init(&state->flow);
    state->flow.state = COFFEE_PUMP_FLOW_WAITING_FOR_SHOT;
    state->flow.reason = COFFEE_PUMP_FLOW_REASON_WAITING_FOR_SHOT;
    state->readiness = COFFEE_PUMP_STRENGTH_UNAVAILABLE;
}

static inline bool coffee_pump_strength_interface_request(
    coffee_pump_strength_state_t *state, uint8_t mode,
    uint32_t expected_idle_generation) {
    if (state == nullptr ||
        (mode != COFFEE_PUMP_INTERFACE_UART &&
         mode != COFFEE_PUMP_INTERFACE_I2C) ||
        expected_idle_generation == 0 || state->shot_active ||
        state->steam_mode ||
        state->idle_generation != expected_idle_generation ||
        state->interface_request_pending || state->interface_request_active ||
        state->idle_request_valid || state->idle_apply_pending ||
        state->active_override || state->brew_flush_override ||
        state->set_ack_uncertain ||
        state->recovery_pending || state->reset_once ||
        state->startup_calibration_state ==
            COFFEE_PUMP_STARTUP_CALIBRATION_PRIMING ||
        state->startup_calibration_state ==
            COFFEE_PUMP_STARTUP_CALIBRATION_RESETTING ||
        state->startup_calibration_state ==
            COFFEE_PUMP_STARTUP_CALIBRATION_VERIFYING) return false;
    state->interface_request_pending = 1;
    state->interface_request_mode = mode;
    state->interface_request_cancelled = 0;
    state->interface_switch_issued = 0;
    state->interface_request_idle_generation = expected_idle_generation;
    return true;
}

/* Called under the existing pump state lock by the serialized owner. */
static inline int coffee_pump_strength_interface_take(
    coffee_pump_strength_state_t *state, uint8_t *mode) {
    if (state == nullptr || mode == nullptr ||
        !state->interface_request_pending) return 0;
    if (state->shot_active || state->idle_generation !=
            state->interface_request_idle_generation) {
        state->interface_request_pending = 0;
        state->interface_request_idle_generation = 0;
        return -1;
    }
    *mode = state->interface_request_mode;
    state->interface_request_pending = 0;
    state->interface_request_active = 1;
    state->interface_request_cancelled = 0;
    state->interface_switch_issued = 0;
    return 1;
}

static inline bool coffee_pump_strength_interface_current(
    const coffee_pump_strength_state_t *state) {
    return state != nullptr && state->interface_request_active &&
        !state->interface_request_cancelled &&
        !state->interface_switch_issued && !state->shot_active &&
        state->idle_generation == state->interface_request_idle_generation;
}

/* Linearization point shared with recorder_make_start under the existing lock. */
static inline bool coffee_pump_strength_interface_begin_switch(
    coffee_pump_strength_state_t *state) {
    if (!coffee_pump_strength_interface_current(state)) return false;
    state->interface_switch_issued = 1;
    return true;
}

static inline void coffee_pump_strength_interface_preempt_for_shot(
    coffee_pump_strength_state_t *state) {
    if (state != nullptr && state->interface_request_active &&
        !state->interface_switch_issued)
        state->interface_request_cancelled = 1;
}

static inline void coffee_pump_strength_interface_finish(
    coffee_pump_strength_state_t *state) {
    if (state == nullptr) return;
    state->interface_request_active = 0;
    state->interface_request_cancelled = 0;
    state->interface_switch_issued = 0;
    state->interface_request_idle_generation = 0;
}

static inline void coffee_pump_strength_worker_available(
    coffee_pump_strength_state_t *state, bool available,
    const char *error = nullptr) {
    if (state == nullptr) return;
    state->worker_available = available ? 1U : 0U;
    state->readiness = available ? COFFEE_PUMP_STRENGTH_WAITING :
                                   COFFEE_PUMP_STRENGTH_UNAVAILABLE;
    coffee_pump_strength_set_error(state, error);
}

static inline bool coffee_pump_strength_brew_flush_set(
    coffee_pump_strength_state_t *state, bool active) {
    if (state == nullptr || active == (state->brew_flush_override != 0))
        return false;
    if (active) {
        if (state->steam_mode || !state->worker_available ||
            state->shot_active || state->active_override ||
            state->idle_request_valid || state->set_ack_uncertain)
            return false;
        state->brew_flush_restore_percent = state->desired_valid ?
            state->desired_percent : COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
        state->desired_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    } else {
        state->desired_percent = state->brew_flush_restore_percent;
        state->idle_apply_pending = 1;
    }
    state->brew_flush_override = active;
    state->desired_valid = 1;
    state->readiness = state->worker_available ?
        COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
    coffee_pump_strength_next_generation(&state->desired_generation);
    return true;
}

static inline bool coffee_pump_strength_select_recipe(
    coffee_pump_strength_state_t *state, const char *recipe_id,
    uint32_t revision, uint32_t percent) {
    if (state == nullptr || revision == 0 || percent > 100U) return false;
    char next_id[COFFEE_SHOT_ID_BYTES] = {};
    if (!coffee_pump_strength_copy_id(next_id, recipe_id)) return false;
    const bool changed = strcmp(state->selected_recipe_id, next_id) != 0 ||
        state->selected_recipe_revision != revision ||
        state->selected_percent != percent;
    if (!changed) return true;
    memcpy(state->selected_recipe_id, next_id, sizeof(next_id));
    state->selected_recipe_revision = revision;
    state->selected_percent = static_cast<uint8_t>(percent);
    state->pending_override = 0;
    state->pending_percent = 0;
    state->pending_recipe_revision = 0;
    state->pending_recipe_id[0] = '\0';
    coffee_pump_strength_next_generation(&state->idle_generation);
    return true;
}

static inline bool coffee_pump_strength_begin_shot(
    coffee_pump_strength_state_t *state, const char *shot_id,
    const char *recipe_id, uint32_t recipe_revision, uint32_t recipe_percent,
    float target_output_g = 0.0f, float target_time_s = 0.0f,
    bool preinfusion_enabled = false, uint8_t preinfusion_start_percent = 30,
    uint16_t preinfusion_target_pressure_mbar = 3000,
    float bloom_duration_s = 5.0f, uint64_t shot_start_us = 0,
    float pressurized_bloom_duration_s = 0.0f) {
    if (state == nullptr || state->brew_flush_override ||
        recipe_revision == 0 || recipe_percent > 100U)
        return false;
    coffee_preinfusion_controller_t preinfusion = {};
    coffee_preinfusion_init(&preinfusion);
    if (preinfusion_enabled && !coffee_preinfusion_begin(&preinfusion,
            true, preinfusion_start_percent,
            preinfusion_target_pressure_mbar, bloom_duration_s,
            shot_start_us, pressurized_bloom_duration_s,
            coffee_victoria_acquisition_abort)) return false;
    char next_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    char next_recipe_id[COFFEE_SHOT_ID_BYTES] = {};
    if (!coffee_pump_strength_copy_id(next_shot_id, shot_id) ||
        !coffee_pump_strength_copy_id(next_recipe_id, recipe_id)) return false;
    const bool idle_request = state->idle_request_valid != 0 &&
        state->desired_valid != 0 && state->desired_percent <= 100U;
    const uint8_t idle_target = state->desired_percent;
    const bool manual_override = idle_request && !state->flow_enabled &&
        !preinfusion_enabled;
    const bool flow_seed = idle_request && state->flow_enabled;
    state->shot_active = 1;
    state->flow_shot_revision = state->flow_revision;
    memcpy(state->shot_id, next_shot_id, sizeof(next_shot_id));
    state->shot_recipe_percent = static_cast<uint8_t>(recipe_percent);
    const bool startup_frequency_ready =
        coffee_pump_strength_startup_calibration_confirmed(state);
    state->active_override = manual_override ? 1U : 0U;
    state->active_override_percent = manual_override ? idle_target : 0U;
    state->frequency_valid = startup_frequency_ready ? 1U : 0U;
    state->frequency_hz = startup_frequency_ready ?
        state->startup_calibration_frequency_hz : 0U;
    state->calibration_ready = startup_frequency_ready ? 1U : 0U;
    state->pending_override = 0;
    state->pending_percent = 0;
    state->pending_recipe_id[0] = '\0';
    state->pending_recipe_revision = 0;
    state->idle_request_valid = 0;
    state->idle_apply_pending = 0;
    state->preinfusion = preinfusion;
    state->desired_percent = preinfusion_enabled ?
        preinfusion_start_percent : idle_request ? idle_target :
        state->shot_recipe_percent;
    coffee_pump_flow_controller_begin_shot(&state->flow,
        &state->flow_settings, target_output_g, target_time_s,
        flow_seed && !preinfusion_enabled ? idle_target :
        state->shot_recipe_percent);
    if (manual_override) {
        coffee_pump_flow_controller_suspend_manual(&state->flow,
                                                   idle_target);
    }
    state->desired_valid = 1;
    state->reset_once = 0;
    if (!state->set_ack_uncertain) {
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        coffee_pump_strength_set_error(state, nullptr);
    }
    coffee_pump_strength_next_generation(&state->idle_generation);
    coffee_pump_strength_next_generation(&state->desired_generation);
    if (preinfusion_enabled)
        state->preinfusion.generation = state->desired_generation;
    return true;
}

static inline bool coffee_pump_strength_preinfusion_observe(
    coffee_pump_strength_state_t *state, uint64_t now_us,
    bool pressure_valid, bool pressure_fresh,
    int32_t filtered_pressure_mbar, float bloom_duration_s,
    float pressurized_bloom_duration_s = 0.0f) {
    if (state == nullptr || !state->shot_active ||
        !state->preinfusion.enabled) return false;
    const uint8_t previous_percent = state->desired_percent;
    const bool changed = coffee_preinfusion_observe(&state->preinfusion,
        true, now_us, pressure_valid, pressure_fresh,
        filtered_pressure_mbar, bloom_duration_s,
        pressurized_bloom_duration_s);
    if (!changed) return false;
    if (state->preinfusion.phase == COFFEE_PREINFUSION_BLOOM ||
        state->preinfusion.phase == COFFEE_PREINFUSION_FAILED) {
        state->desired_percent = 0;
    } else if (state->preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
               !state->active_override) {
        state->desired_percent = state->shot_recipe_percent;
        if (!state->flow.pressure_limited)
            state->flow.output_percent = state->shot_recipe_percent;
    }
    if (state->desired_percent != previous_percent) {
        state->desired_valid = 1;
        if (!state->set_ack_uncertain) {
            state->readiness = state->worker_available ?
                COFFEE_PUMP_STRENGTH_WAITING :
                COFFEE_PUMP_STRENGTH_UNAVAILABLE;
            coffee_pump_strength_set_error(state, nullptr);
        }
        coffee_pump_strength_next_generation(&state->desired_generation);
    }
    return true;
}

static inline bool coffee_pump_strength_preinfusion_set_drive(
    coffee_pump_strength_state_t *state, uint32_t percent) {
    if (state == nullptr || !state->shot_active ||
        !state->preinfusion.enabled ||
        state->preinfusion.phase != COFFEE_PREINFUSION_PRESSURIZED_BLOOM ||
        percent > 100U) return false;
    if (state->desired_percent == percent) return true;
    state->desired_percent = static_cast<uint8_t>(percent);
    state->desired_valid = 1U;
    if (!state->set_ack_uncertain) {
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING :
            COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        coffee_pump_strength_set_error(state, nullptr);
    }
    coffee_pump_strength_next_generation(&state->desired_generation);
    return true;
}

static inline bool coffee_pump_strength_override(
    coffee_pump_strength_state_t *state, uint32_t percent,
    const char *expected_shot_id, uint32_t expected_idle_generation) {
    if (state == nullptr || percent > 100U || state->set_ack_uncertain ||
        state->brew_flush_override)
        return false;
    if (state->shot_active) {
        if (state->preinfusion.enabled &&
            state->preinfusion.phase != COFFEE_PREINFUSION_BREWING)
            return false;
        if (expected_shot_id == nullptr || expected_shot_id[0] == '\0' ||
            expected_idle_generation != 0 ||
            strcmp(state->shot_id, expected_shot_id) != 0) return false;
        if (state->active_override &&
            state->active_override_percent == percent) return true;
        state->active_override = 1;
        state->active_override_percent = static_cast<uint8_t>(percent);
        state->desired_percent = static_cast<uint8_t>(percent);
        coffee_pump_flow_controller_suspend_manual(&state->flow,
            state->desired_percent);
        state->desired_valid = 1;
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        coffee_pump_strength_set_error(state, nullptr);
        coffee_pump_strength_next_generation(&state->desired_generation);
        return true;
    }
    if (state->steam_mode ||
        (expected_shot_id != nullptr && expected_shot_id[0] != '\0') ||
        expected_idle_generation == 0 ||
        expected_idle_generation != state->idle_generation ||
        state->selected_recipe_id[0] == '\0' ||
        state->selected_recipe_revision == 0 ||
        !coffee_pump_strength_startup_calibration_confirmed(state)) return false;
    state->pending_override = 0;
    state->pending_percent = 0;
    state->pending_recipe_id[0] = '\0';
    state->pending_recipe_revision = 0;
    state->idle_request_valid = 1;
    state->idle_apply_pending = 1;
    state->reset_once = 0;
    state->desired_percent = static_cast<uint8_t>(percent);
    state->desired_valid = 1;
    state->readiness = state->worker_available ?
        COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
    coffee_pump_strength_set_error(state, nullptr);
    coffee_pump_strength_next_generation(&state->desired_generation);
    coffee_pump_strength_next_generation(&state->idle_generation);
    return true;
}

static inline void coffee_pump_strength_reset_idle(
    coffee_pump_strength_state_t *state) {
    state->pending_override = 0;
    state->pending_percent = 0;
    state->pending_recipe_id[0] = '\0';
    state->pending_recipe_revision = 0;
    state->idle_request_valid = 0;
    state->idle_apply_pending = 1;
    state->reset_once = 0;
    state->recovery_pending = state->set_ack_uncertain ? 1U : 0U;
    state->desired_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    state->desired_valid = 1;
    if (!state->set_ack_uncertain) {
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        coffee_pump_strength_set_error(state, nullptr);
    }
    coffee_pump_strength_next_generation(&state->desired_generation);
    coffee_pump_strength_next_generation(&state->idle_generation);
}

/* Publish the new mode and its idle target together. A live shot keeps
 * actuator authority until it ends. */
static inline bool coffee_pump_strength_update_steam_mode(
    coffee_pump_strength_state_t *state, bool active) {
    if (active == (state->steam_mode != 0)) return false;
    state->steam_mode = active;
    if (!active || state->shot_active) return false;
    if (state->brew_flush_override)
        state->brew_flush_restore_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    coffee_pump_strength_reset_idle(state);
    return true;
}

static inline bool coffee_pump_strength_reset(
    coffee_pump_strength_state_t *state, const char *expected_shot_id,
    uint32_t expected_idle_generation, uint64_t handback_us = 0) {
    if (state == nullptr || state->brew_flush_override) return false;
    if (state->shot_active) {
        if (expected_shot_id == nullptr || expected_shot_id[0] == '\0' ||
            expected_idle_generation != 0 ||
            strcmp(state->shot_id, expected_shot_id) != 0) return false;
        if (!state->active_override) {
            if (!state->set_ack_uncertain) return true;
            state->recovery_pending = 1;
            state->reset_once = 1;
            coffee_pump_strength_next_generation(&state->desired_generation);
            return true;
        }
        state->active_override = 0;
        state->active_override_percent = 0;
        if (state->flow.enabled) {
            coffee_pump_flow_controller_handback(&state->flow,
                state->desired_percent, handback_us);
            if (state->set_ack_uncertain) {
                state->recovery_pending = 1;
                state->reset_once = 1;
                coffee_pump_strength_next_generation(&state->desired_generation);
            }
            return true;
        }
        state->desired_percent = state->shot_recipe_percent;
        state->desired_valid = 1;
        if (!state->set_ack_uncertain) {
            state->readiness = state->worker_available ?
                COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
            coffee_pump_strength_set_error(state, nullptr);
        }
        coffee_pump_strength_next_generation(&state->desired_generation);
        if (state->set_ack_uncertain) {
            state->recovery_pending = 1;
            state->reset_once = 1;
        }
        return true;
    }
    if (state->steam_mode ||
        (expected_shot_id != nullptr && expected_shot_id[0] != '\0') ||
        expected_idle_generation == 0 ||
        expected_idle_generation != state->idle_generation ||
        (!state->set_ack_uncertain &&
         !coffee_pump_strength_startup_calibration_confirmed(state)))
        return false;
    coffee_pump_strength_reset_idle(state);
    return true;
}

static inline bool coffee_pump_strength_end_shot(
    coffee_pump_strength_state_t *state, const char *expected_shot_id,
    uint32_t end_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT) {
    if (state == nullptr || !state->shot_active || expected_shot_id == nullptr ||
        strcmp(state->shot_id, expected_shot_id) != 0 || end_percent > 100U)
        return false;
    state->shot_active = 0;
    state->active_override = 0;
    state->active_override_percent = 0;
    state->idle_request_valid = 0;
    state->idle_apply_pending = 1;
    state->shot_id[0] = '\0';
    coffee_preinfusion_init(&state->preinfusion);
    const bool startup_frequency_ready =
        coffee_pump_strength_startup_calibration_confirmed(state);
    state->frequency_valid = startup_frequency_ready ? 1U : 0U;
    state->frequency_hz = startup_frequency_ready ?
        state->startup_calibration_frequency_hz : 0U;
    state->calibration_ready = startup_frequency_ready ? 1U : 0U;
    coffee_pump_flow_controller_init(&state->flow);
    state->flow.state = state->flow_enabled ?
        COFFEE_PUMP_FLOW_WAITING_FOR_SHOT : COFFEE_PUMP_FLOW_OFF;
    state->flow.reason = state->flow_enabled ?
        COFFEE_PUMP_FLOW_REASON_WAITING_FOR_SHOT :
        COFFEE_PUMP_FLOW_REASON_DISABLED;
    state->desired_percent = state->steam_mode ?
        COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT : static_cast<uint8_t>(end_percent);
    state->desired_valid = 1;
    state->reset_once = 0;
    if (!state->set_ack_uncertain) {
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        coffee_pump_strength_set_error(state, nullptr);
    }
    coffee_pump_strength_next_generation(&state->idle_generation);
    coffee_pump_strength_next_generation(&state->desired_generation);
    return true;
}

static inline bool coffee_pump_strength_flow_configure_settings(
    coffee_pump_strength_state_t *state,
    const coffee_pump_flow_settings_t *settings,
    uint32_t expected_revision) {
    if (state == nullptr || !coffee_pump_flow_settings_valid(settings) ||
        expected_revision != state->flow_revision ||
        state->flow_revision >= 0x7ffffffeU) return false;
    const bool enabled = settings->enabled != 0U;
    state->flow_settings = *settings;
    state->flow_enabled = settings->enabled;
    state->flow_delay_ms = settings->delay_ms;
    ++state->flow_revision;
    if (!enabled && state->shot_active) {
        const bool had_automated_trim = state->flow.enabled != 0;
        coffee_pump_flow_controller_disable(&state->flow);
        if (had_automated_trim && !state->active_override &&
            state->desired_percent != state->shot_recipe_percent) {
            state->desired_percent = state->shot_recipe_percent;
            state->desired_valid = 1;
            if (!state->set_ack_uncertain) {
                state->readiness = state->worker_available ?
                    COFFEE_PUMP_STRENGTH_WAITING :
                    COFFEE_PUMP_STRENGTH_UNAVAILABLE;
                coffee_pump_strength_set_error(state, nullptr);
            }
            coffee_pump_strength_next_generation(&state->desired_generation);
        }
    } else if (enabled && state->shot_active && !state->flow.enabled) {
        state->flow.state = COFFEE_PUMP_FLOW_NEXT_SHOT;
        state->flow.reason = COFFEE_PUMP_FLOW_REASON_NEXT_SHOT;
    } else if (!state->shot_active) {
        state->flow.state = enabled ? COFFEE_PUMP_FLOW_WAITING_FOR_SHOT :
            COFFEE_PUMP_FLOW_OFF;
        state->flow.reason = enabled ?
            COFFEE_PUMP_FLOW_REASON_WAITING_FOR_SHOT :
            COFFEE_PUMP_FLOW_REASON_DISABLED;
    }
    return true;
}

static inline bool coffee_pump_strength_flow_learning_promote(
    coffee_pump_strength_state_t *state, const char *ended_shot_id,
    uint32_t expected_flow_revision, uint32_t expected_shot_revision,
    const coffee_pump_flow_learning_state_t *learning) {
    if (state == nullptr || ended_shot_id == nullptr ||
        ended_shot_id[0] == '\0' ||
        !coffee_pump_flow_learning_state_valid(learning) ||
        state->flow_revision != expected_flow_revision ||
        state->flow_shot_revision != expected_shot_revision ||
        (state->shot_active && strcmp(state->shot_id, ended_shot_id) == 0))
        return false;
    state->flow_settings.drive_exponent =
        learning->mean_drive_exponent;
    state->flow_settings.pressure_coefficient_per_bar =
        learning->mean_pressure_coefficient_per_bar;
    state->flow_settings.delay_ms = learning->delay_ms;
    state->flow_delay_ms = learning->delay_ms;
    return true;
}

static inline bool coffee_pump_strength_flow_configure(
    coffee_pump_strength_state_t *state, bool enabled, uint32_t delay_ms,
    uint32_t expected_revision) {
    if (state == nullptr || delay_ms > 5000U) return false;
    coffee_pump_flow_settings_t settings = state->flow_settings;
    settings.enabled = enabled ? 1U : 0U;
    settings.delay_ms = static_cast<uint16_t>(delay_ms);
    return coffee_pump_strength_flow_configure_settings(
        state, &settings, expected_revision);
}

static inline bool coffee_pump_strength_flow_observe(
    coffee_pump_strength_state_t *state, bool onset_valid,
    uint64_t onset_us, uint32_t current_scale_epoch,
    uint32_t onset_scale_epoch, uint32_t sample_scale_epoch,
    bool sample_valid, bool flow_valid,
    uint32_t sample_generation, uint32_t sample_sequence,
    uint64_t sample_received_us, int32_t reported_flow_cg_s,
    uint64_t now_us, uint32_t shot_scale_epoch = 0,
    bool pressure_fresh = true, int32_t filtered_pressure_mbar = 0,
    const coffee_pump_flow_model_t *model = nullptr,
    uint32_t pressure_sequence = 0U,
    uint64_t pressure_received_us = 0U,
    bool ramp_complete = false, bool normal_flow_allowed = true,
    uint64_t handoff_us = 0U) {
    if (state == nullptr) return false;
    uint8_t desired = state->desired_percent;
    (void)coffee_pump_flow_controller_observe(&state->flow,
        state->shot_active != 0, state->active_override != 0,
        state->desired_percent, onset_valid, onset_us,
        current_scale_epoch, onset_scale_epoch, sample_scale_epoch,
        sample_valid, flow_valid,
        sample_generation, sample_sequence, sample_received_us,
        reported_flow_cg_s, now_us, &desired, shot_scale_epoch,
        pressure_fresh, filtered_pressure_mbar, model, pressure_sequence,
        pressure_received_us, ramp_complete,
        state->acknowledged_valid != 0, state->acknowledged_percent,
        normal_flow_allowed, handoff_us);
    if (state->shot_active && state->flow_enabled && !state->flow.enabled &&
        !state->flow.pressure_limited) {
        state->flow.state = COFFEE_PUMP_FLOW_NEXT_SHOT;
        state->flow.reason = COFFEE_PUMP_FLOW_REASON_NEXT_SHOT;
    }
    if (state->active_override) {
        if (state->flow.pressure_release_seen) {
            desired = static_cast<uint8_t>(fminf(state->active_override_percent,
                state->flow.shot_drive_ceiling_percent));
            state->flow.output_percent = static_cast<float>(desired);
        } else if (!state->flow.pressure_limited ||
                   desired >= state->desired_percent) {
            return false;
        }
    }
    if (desired == state->desired_percent) return false;
    state->desired_percent = desired;
    state->desired_valid = 1;
    if (!state->set_ack_uncertain) {
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        coffee_pump_strength_set_error(state, nullptr);
    }
    coffee_pump_strength_next_generation(&state->desired_generation);
    return true;
}

static inline bool coffee_pump_strength_target_snapshot(
    const coffee_pump_strength_state_t *state, uint8_t *percent,
    bool *shot_active, char shot_id[COFFEE_SHOT_ID_BYTES]) {
    if (state == nullptr || percent == nullptr || shot_active == nullptr ||
        shot_id == nullptr ||
        !state->worker_available || !state->desired_valid ||
        (state->set_ack_uncertain && !state->recovery_pending) ||
        (!state->set_ack_uncertain && !state->shot_active &&
         !state->reset_once &&
         !state->idle_apply_pending &&
         !state->brew_flush_override)) return false;
    if (state->acknowledged_valid &&
        state->acknowledged_percent == state->desired_percent &&
        !state->set_ack_uncertain && !state->reset_once &&
        !state->idle_apply_pending) return false;
    *percent = state->desired_percent;
    *shot_active = state->shot_active != 0;
    memcpy(shot_id, state->shot_id, sizeof(state->shot_id));
    return true;
}

static inline void coffee_pump_strength_failure(
    coffee_pump_strength_state_t *state, const char *error) {
    if (state == nullptr) return;
    const bool set_ack_lost = error != nullptr &&
        strcmp(error, "set_no_ack") == 0;
    if (set_ack_lost) {
        state->set_ack_uncertain = 1;
        state->recovery_pending = 1;
    }
    state->readiness = COFFEE_PUMP_STRENGTH_ERROR;
    coffee_pump_strength_set_error(state, error);
}

static inline bool coffee_pump_strength_record_set_ack(
    coffee_pump_strength_state_t *state, uint32_t percent) {
    if (state == nullptr || percent > 100U) return false;
    state->acknowledged_valid = 1;
    state->acknowledged_percent = static_cast<uint8_t>(percent);
    state->set_ack_uncertain = 0;
    state->recovery_pending = 0;
    coffee_pump_strength_set_error(state, nullptr);
    if (state->desired_percent == percent) {
        state->readiness = COFFEE_PUMP_STRENGTH_READY;
        state->reset_once = 0;
        state->idle_apply_pending = 0;
    } else {
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING :
            COFFEE_PUMP_STRENGTH_UNAVAILABLE;
    }
    return true;
}

static inline void coffee_pump_strength_startup_calibration_update(
    coffee_pump_strength_state_t *state, uint8_t calibration_state,
    bool frequency_valid, uint8_t frequency_hz, bool get_valid,
    uint8_t get_percent, const char *error) {
    if (state == nullptr) return;
    const bool confirmed = calibration_state ==
            COFFEE_PUMP_STARTUP_CALIBRATION_READY &&
        frequency_valid &&
        coffee_pump_strength_frequency_plausible(frequency_hz) &&
        get_valid && get_percent == 0U;
    state->startup_calibration_state = confirmed ? calibration_state :
        calibration_state == COFFEE_PUMP_STARTUP_CALIBRATION_READY ?
            COFFEE_PUMP_STARTUP_CALIBRATION_VERIFYING : calibration_state;
    state->startup_calibration_valid = confirmed ? 1U : 0U;
    state->startup_calibration_frequency_valid = frequency_valid ? 1U : 0U;
    state->startup_calibration_frequency_hz = frequency_valid ? frequency_hz : 0U;
    state->startup_calibration_get_valid = get_valid ? 1U : 0U;
    state->startup_calibration_get_percent = get_valid ? get_percent : 0U;
    state->frequency_valid = confirmed ? 1U : 0U;
    state->frequency_hz = confirmed ? frequency_hz : 0U;
    state->calibration_ready = confirmed ? 1U : 0U;
    coffee_text_copy(state->startup_calibration_error,
        sizeof(state->startup_calibration_error), error == nullptr ? "" : error);
    if (confirmed && !state->shot_active && !state->idle_request_valid) {
        state->desired_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
        state->desired_valid = 1;
        state->idle_apply_pending = 1;
        state->reset_once = 0;
        state->readiness = state->worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING :
            COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        coffee_pump_strength_next_generation(&state->desired_generation);
    }
}

#endif
