#include "brew_safety.h"

#include <stdio.h>
#include <stdlib.h>

static void require(bool condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

static coffee_brew_input_t fresh(void) {
    coffee_brew_input_t input = {0};
    input.now_us = 1200000;
    input.last_gicar_rx_us = 1100000;
    input.last_lcc_rx_us = 1100000;
    input.sensor_rx_us = 1100000;
    input.brew_button_rx_us = 1100000;
    input.brew_rise_rx_us = 1150000;
    input.pump_rx_us = 1100000;
    input.valve_rx_us = 1100000;
    input.sensor_temperature_c = 93.5f;
    input.steam_mode_known = 1;
    input.gicar_known = 1;
    input.lcc_known = 1;
    input.timer_known = 1;
    input.timer_state = 3;
    input.pump = 1;
    input.valve = 1;
    return input;
}

int main(void) {
    coffee_brew_input_t input = fresh();
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_SAFE,
            "fresh idle control inputs are safe");
    require(coffee_brew_path_active(&input, 1090000),
            "fresh pump and valve after brew start admit the path");
    require(!coffee_brew_path_active(&input, 1100001),
            "path samples before the start are rejected");
    require(coffee_brew_timer_is_idle(1) && coffee_brew_timer_is_idle(4) &&
            !coffee_brew_timer_is_idle(3), "timer phase distinguishes idle and shot");
    input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_CLEANING &&
            !coffee_brew_timer_is_idle(COFFEE_MACHINE_TIMER_CLEANING),
            "cleaning is a distinct non-shot control phase");
    input.timer_state = COFFEE_MACHINE_TIMER_SHOT;

    input = fresh();
    input.timer_state = 2;
    input.pump = 0;
    input.valve = 0;
    input.steam_button_rx_us = 1100000;
    input.hot_water_button_rx_us = 1100000;
    input.original_lcc_known = 1;
    input.original_lcc_rx_us = 1100000;
    input.original_pump = 0;
    input.original_valve = 0;
    require(coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false),
            "fresh original idle LCC and Gicar inputs admit startup prime");
    input.pump = 1;
    input.valve = 1;
    require(coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false),
            "startup pump output does not invalidate the original idle gate");
    input.pump = 0;
    input.valve = 0;
    input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false), "cleaning blocks startup prime");
    input.timer_state = COFFEE_MACHINE_TIMER_READY;
    require(!coffee_brew_startup_prime_safe(&input, 1200000, true, false,
            false, false), "a live shot blocks startup prime");
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, true,
            false, false), "an idle pump control action blocks startup prime");
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            true, false), "an active manual override blocks startup prime");
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, true), "pending handback blocks startup prime");
    input.original_lcc_known = 0;
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false), "unknown original LCC input defers startup prime");
    input.original_lcc_known = 1;
    input.steam_mode = 1;
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false), "steam mode blocks startup prime");
    input.steam_mode = 0;
    input.brew_button = 1;
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false), "a held brew button blocks startup prime");
    input.brew_button = 0;
    input.original_pump = 1;
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false),
            "startup gate reads the original pump bit even if output is clear");
    input.original_pump = 0;
    input.last_gicar_rx_us = 699999;
    require(!coffee_brew_startup_prime_safe(&input, 1200000, false, false,
            false, false), "stale Gicar input defers startup prime");

    input.last_gicar_rx_us = 699999;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_GICAR_STALE,
            "stale Gicar input blocks control");
    input = fresh(); input.pump_rx_us = 699999;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_LCC_STALE,
            "stale LCC path input blocks control");
    input = fresh(); input.sensor_rx_us = 699999;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_SENSOR_STALE,
            "stale sensor input blocks control");
    input = fresh(); input.steam_mode_known = 0;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_MODE_UNKNOWN,
            "uncertain mode blocks control");
    input = fresh(); input.steam_mode = 1;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_STEAM_ACTIVE,
            "steam mode blocks control");
    input = fresh(); input.steam_button = 1;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_STEAM_BUTTON,
            "steam button blocks control");
    input = fresh(); input.hot_water_button = 1;
    require(coffee_brew_input_safety(&input) == COFFEE_BREW_INPUT_HOT_WATER,
            "hot-water button blocks control");

    input = fresh();
    input.timer_state = COFFEE_MACHINE_TIMER_READY;
    input.steam_mode = 1;
    input.hot_water_button = 1;
    input.hot_water_button_rx_us = 1100000;
    require(coffee_brew_steam_input_safe(&input),
            "fresh held water input is allowed by steam control safety");
    input.now_us = 3300000;
    input.last_gicar_rx_us = input.last_lcc_rx_us = input.sensor_rx_us =
        input.pump_rx_us = input.valve_rx_us =
        input.hot_water_button_rx_us = 3200000;
    require(coffee_brew_steam_input_safe(&input) &&
            coffee_brew_steam_pump_exit_suppressed(&input, 3300000),
            "fresh held water continues suppressing pump-exit evidence after a long hold");
    input.hot_water_button = 0;
    require(!coffee_brew_steam_pump_exit_suppressed(&input, 3300000),
            "water release restores ordinary steam pump-exit evidence");
    input.steam_mode = 0;
    input.hot_water_button = 1;
    require(!coffee_brew_steam_input_safe(&input) &&
            !coffee_brew_steam_pump_exit_suppressed(&input, 3300000),
            "water hold outside known steam remains stock behavior");

    input = fresh(); input.telemetry_gap_generation = 4;
    require(coffee_brew_telemetry_gap_changed(&input, 3),
            "telemetry gap invalidates prior admission");
    input.telemetry_gap_generation = 3; input.machine_event_lost = 1;
    require(!coffee_brew_telemetry_gap_changed(&input, 3),
            "retained ring lifetime counter is not a consumer gap");
    require(!coffee_brew_epoch_current(5, 6),
            "revoked session epoch cannot publish old work");
    puts("PASS freshness, phase, steam, hot-water, path and revocation gates");
    return 0;
}
