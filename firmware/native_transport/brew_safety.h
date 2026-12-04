#ifndef COFFEE_BREW_SAFETY_H
#define COFFEE_BREW_SAFETY_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "data_plane.h"

#define COFFEE_BREW_MAX_INPUT_AGE_US 500000ULL

typedef enum {
    COFFEE_BREW_INPUT_SAFE = 0,
    COFFEE_BREW_INPUT_CLOCK_MISSING,
    COFFEE_BREW_INPUT_GICAR_STALE,
    COFFEE_BREW_INPUT_LCC_STALE,
    COFFEE_BREW_INPUT_SENSOR_STALE,
    COFFEE_BREW_INPUT_MODE_UNKNOWN,
    COFFEE_BREW_INPUT_STEAM_ACTIVE,
    COFFEE_BREW_INPUT_STEAM_BUTTON,
    COFFEE_BREW_INPUT_HOT_WATER,
    COFFEE_BREW_INPUT_CLEANING,
} coffee_brew_input_safety_t;

static inline bool coffee_brew_rx_fresh(const coffee_brew_input_t *input,
                                        uint64_t rx_us) {
    return input != 0 && rx_us != 0 && rx_us <= input->now_us &&
        input->now_us - rx_us <= COFFEE_BREW_MAX_INPUT_AGE_US;
}

static inline coffee_brew_input_safety_t coffee_brew_input_safety(
    const coffee_brew_input_t *input) {
    if (input == 0 || input->now_us == 0)
        return COFFEE_BREW_INPUT_CLOCK_MISSING;
    if (!input->gicar_known ||
        !coffee_brew_rx_fresh(input, input->last_gicar_rx_us))
        return COFFEE_BREW_INPUT_GICAR_STALE;
    if (!input->lcc_known ||
        !coffee_brew_rx_fresh(input, input->last_lcc_rx_us) ||
        !coffee_brew_rx_fresh(input, input->pump_rx_us) ||
        !coffee_brew_rx_fresh(input, input->valve_rx_us))
        return COFFEE_BREW_INPUT_LCC_STALE;
    if (!input->steam_mode_known) return COFFEE_BREW_INPUT_MODE_UNKNOWN;
    if (input->steam_mode) return COFFEE_BREW_INPUT_STEAM_ACTIVE;
    if (input->timer_state == COFFEE_MACHINE_TIMER_CLEANING)
        return COFFEE_BREW_INPUT_CLEANING;
    if (input->steam_button) return COFFEE_BREW_INPUT_STEAM_BUTTON;
    if (input->hot_water_button) return COFFEE_BREW_INPUT_HOT_WATER;
    if (!coffee_brew_rx_fresh(input, input->sensor_rx_us) ||
        !isfinite(input->sensor_temperature_c))
        return COFFEE_BREW_INPUT_SENSOR_STALE;
    return COFFEE_BREW_INPUT_SAFE;
}

static inline const char *coffee_brew_input_safety_name(
    coffee_brew_input_safety_t reason) {
    switch (reason) {
        case COFFEE_BREW_INPUT_CLOCK_MISSING: return "missing_native_clock";
        case COFFEE_BREW_INPUT_GICAR_STALE: return "stale_gicar";
        case COFFEE_BREW_INPUT_LCC_STALE: return "stale_lcc";
        case COFFEE_BREW_INPUT_SENSOR_STALE: return "stale_temperature";
        case COFFEE_BREW_INPUT_MODE_UNKNOWN: return "mode_uncertain";
        case COFFEE_BREW_INPUT_STEAM_ACTIVE: return "steam_active";
        case COFFEE_BREW_INPUT_STEAM_BUTTON: return "steam_button_event";
        case COFFEE_BREW_INPUT_HOT_WATER: return "hot_water_button_event";
        case COFFEE_BREW_INPUT_CLEANING: return "cleaning_cycle";
        default: return "safe";
    }
}

static inline bool coffee_brew_timer_is_idle(uint8_t state) {
    return state == COFFEE_MACHINE_TIMER_OFF || state == COFFEE_MACHINE_TIMER_WARMING ||
        state == COFFEE_MACHINE_TIMER_COOLING || state == COFFEE_MACHINE_TIMER_READY ||
        state == COFFEE_MACHINE_TIMER_LAST_SHOT;
}

/* Steam PID deliberately permits the hot-water button. All sensor and
 * controller observations remain bounded by native receive timestamps. */
static inline bool coffee_brew_steam_input_safe(
    const coffee_brew_input_t *input) {
    return input != 0 && input->now_us != 0 && input->gicar_known &&
        coffee_brew_rx_fresh(input, input->last_gicar_rx_us) &&
        input->lcc_known &&
        coffee_brew_rx_fresh(input, input->last_lcc_rx_us) &&
        coffee_brew_rx_fresh(input, input->pump_rx_us) &&
        coffee_brew_rx_fresh(input, input->valve_rx_us) &&
        coffee_brew_rx_fresh(input, input->sensor_rx_us) &&
        isfinite(input->sensor_temperature_c) && input->steam_mode_known &&
        input->steam_mode && input->timer_known &&
        coffee_brew_timer_is_idle(input->timer_state);
}

static inline bool coffee_brew_steam_pump_exit_suppressed(
    const coffee_brew_input_t *input, uint64_t at_us) {
    return input != 0 && at_us >= input->hot_water_button_rx_us &&
        input->steam_mode_known && input->steam_mode &&
        input->hot_water_button && input->hot_water_button_rx_us != 0 &&
        at_us - input->hot_water_button_rx_us <=
            COFFEE_BREW_MAX_INPUT_AGE_US;
}

static inline bool coffee_brew_startup_prime_safe(
    const coffee_brew_input_t *input, uint64_t now_us, bool shot_active,
    bool idle_control_active, bool active_override, bool reset_pending) {
    if (input == 0 || now_us == 0 || shot_active || idle_control_active ||
        active_override || reset_pending || !input->gicar_known ||
        !input->lcc_known || !input->original_lcc_known ||
        !input->steam_mode_known || input->steam_mode || input->brew_button ||
        input->steam_button || input->hot_water_button ||
        input->original_pump || input->original_valve ||
        input->timer_state == COFFEE_MACHINE_TIMER_SHOT ||
        input->timer_state == COFFEE_MACHINE_TIMER_CLEANING) return false;
    const uint64_t timestamps[] = {
        input->last_gicar_rx_us,
        input->last_lcc_rx_us,
        input->original_lcc_rx_us,
        input->brew_button_rx_us,
        input->steam_button_rx_us,
        input->hot_water_button_rx_us,
    };
    for (size_t index = 0; index < sizeof(timestamps) / sizeof(timestamps[0]);
         index++) {
        if (timestamps[index] == 0 || timestamps[index] > now_us ||
            now_us - timestamps[index] > COFFEE_BREW_MAX_INPUT_AGE_US)
            return false;
    }
    return true;
}

static inline bool coffee_brew_path_active(const coffee_brew_input_t *input,
                                           uint64_t shot_start_us) {
    return input != 0 && input->pump && input->valve &&
        input->last_lcc_rx_us >= shot_start_us &&
        input->pump_rx_us >= shot_start_us &&
        input->valve_rx_us >= shot_start_us;
}

static inline bool coffee_brew_original_path_active(
    const coffee_brew_input_t *input, uint64_t shot_start_us) {
    return input != 0 && input->original_lcc_known &&
        input->original_pump && input->original_valve &&
        input->original_lcc_rx_us >= shot_start_us;
}

static inline bool coffee_brew_telemetry_gap_changed(
    const coffee_brew_input_t *input, uint32_t previous_gap_generation) {
    return input != 0 &&
        input->telemetry_gap_generation != previous_gap_generation;
}

static inline bool coffee_brew_epoch_current(uint32_t arm_epoch,
                                             uint32_t current_epoch) {
    return arm_epoch == current_epoch;
}

#endif
