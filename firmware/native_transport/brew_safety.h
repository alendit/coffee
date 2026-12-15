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

#ifdef __cplusplus
#define COFFEE_INPUT_ASSERT static_assert
#else
#define COFFEE_INPUT_ASSERT _Static_assert
#endif
COFFEE_INPUT_ASSERT(sizeof(coffee_brew_input_safety_t) == 4 &&
                    sizeof(coffee_brew_input_t) == 208 &&
                    offsetof(coffee_brew_input_t, sensor_temperature_c) == 88 &&
                    offsetof(coffee_brew_input_t, steam_mode_known) == 104 &&
                    offsetof(coffee_brew_input_t, original_lcc_rx_us) == 120 &&
                    offsetof(coffee_brew_input_t, heater_actual_rx_us) == 168,
                    "Rust machine snapshot layout");
#undef COFFEE_INPUT_ASSERT

#ifdef __cplusplus
extern "C" {
#endif
#ifndef ESP_PLATFORM
bool coffee_brew_rx_fresh(const coffee_brew_input_t *input,
                                        uint64_t rx_us);
coffee_brew_input_safety_t coffee_brew_input_safety(
    const coffee_brew_input_t *input);
const char *coffee_brew_input_safety_name(
    coffee_brew_input_safety_t reason);
bool coffee_brew_timer_is_idle(uint8_t state);
#endif
bool coffee_brew_steam_input_safe(
    const coffee_brew_input_t *input);
bool coffee_brew_steam_pump_exit_suppressed(
    const coffee_brew_input_t *input, uint64_t at_us);
bool coffee_brew_startup_prime_safe(
    const coffee_brew_input_t *input, uint64_t now_us, bool shot_active,
    bool idle_control_active, bool active_override, bool reset_pending);
#ifndef ESP_PLATFORM
bool coffee_brew_path_active(const coffee_brew_input_t *input,
                                           uint64_t shot_start_us);
bool coffee_brew_original_path_active(
    const coffee_brew_input_t *input, uint64_t shot_start_us);
bool coffee_brew_telemetry_gap_changed(
    const coffee_brew_input_t *input, uint32_t previous_gap_generation);
#endif
#ifdef __cplusplus
}
#endif

static inline bool coffee_brew_epoch_current(uint32_t arm_epoch,
                                             uint32_t current_epoch) {
    return arm_epoch == current_epoch;
}

#endif
