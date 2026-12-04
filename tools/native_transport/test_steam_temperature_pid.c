#include "steam_temperature_pid.h"

#include <stdio.h>
#include <stdlib.h>

static void require(bool condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

static void test_higher_kd_keeps_braking_as_heating_slows(void) {
    coffee_steam_pid_config_t low_config = {140.0f, 0.2f, 0.07f, 12.0f};
    coffee_steam_pid_config_t high_config = low_config;
    high_config.kd = 24.0f;
    coffee_steam_pid_state_t low = {0}, high = {0};
    for (unsigned sample = 0; sample <= 240; ++sample) {
        /* Same measured warmup for both gains: fast rise, then coast slowly
         * toward target. This isolates gain direction from plant dynamics. */
        float temperature = sample <= 120 ? 100.0f + 0.3f * sample :
            136.0f + 0.02f * (sample - 120);
        uint64_t rx_us = 1000000ULL + 250000ULL * sample;
        float low_demand = -1.0f, high_demand = -1.0f;
        require(coffee_steam_pid_step(&low, &low_config, rx_us, temperature,
                    &low_demand) == 0 &&
                coffee_steam_pid_step(&high, &high_config, rx_us, temperature,
                    &high_demand) == 0, "warmup samples are accepted");
        require(low.integral == high.integral,
                "derivative braking does not change admitted integral heat");
        require(low_config.ki * low.integral <= 1.0f &&
                high_config.ki * high.integral <= 1.0f,
                "stored integral heat cannot exceed full heater duty");
        if (high_demand > low_demand + 0.0001f) {
            fprintf(stderr, "At %.2f C, Kd=12 demand=%.3f I=%.3f; "
                    "Kd=24 demand=%.3f I=%.3f\n", temperature,
                    low_demand, low_config.ki * low.integral,
                    high_demand, high_config.ki * high.integral);
            require(false, "higher Kd must not increase heat on the same rising-temperature trace");
        }
    }
}

static void test_integral_holds_target_and_unwinds_after_overshoot(void) {
    coffee_steam_pid_config_t config = {140.0f, 0.2f, 0.07f, 0.0f};
    coffee_steam_pid_state_t state = {0};
    uint64_t rx_us = 1000000ULL;
    float demand = 0.0f;
    for (unsigned sample = 0; sample < 100; ++sample) {
        require(coffee_steam_pid_step(&state, &config, rx_us, 139.0f,
                    &demand) == 0, "holding samples are accepted");
        rx_us += 500000ULL;
    }
    float holding_integral = state.integral;
    require(demand > 0.9f && holding_integral > 0.0f,
            "integral still supplies heat to close a persistent temperature error");
    require(coffee_steam_pid_step(&state, &config, rx_us, 140.0f,
                &demand) == 0 && demand > 0.7f &&
                state.integral == holding_integral,
            "integral can maintain heat at the raw target without an offset");
    rx_us += 500000ULL;
    require(coffee_steam_pid_step(&state, &config, rx_us, 145.0f,
                &demand) == 0 && demand == 0.0f &&
                state.integral < holding_integral,
            "overshoot unwinds integral even when proportional demand is below zero");
    for (unsigned sample = 0; sample < 20; ++sample) {
        rx_us += 500000ULL;
        require(coffee_steam_pid_step(&state, &config, rx_us, 145.0f,
                    &demand) == 0, "overshoot samples are accepted");
    }
    require(state.integral == 0.0f && demand == 0.0f,
            "heater-only integral empties without storing negative heat");
}

int main(void) {
    test_higher_kd_keeps_braking_as_heating_slows();
    test_integral_holds_target_and_unwinds_after_overshoot();
    coffee_steam_pid_config_t config = {140.0f, 0.1f, 0.0f, 1.0f};
    coffee_steam_pid_state_t state = {0};
    float demand = -1.0f;
    require(coffee_steam_pid_step(&state, &config, 1000000, 139.0f,
            &demand) == 0 && demand == 0.1f && state.filtered_derivative == 0.0f,
            "first sample initializes derivative and uses proportional demand");
    require(coffee_steam_pid_step(&state, &config, 1500000, 139.5f,
            &demand) == 0 && state.filtered_derivative < 0.0f && demand == 0.0f,
            "derivative is on measured temperature and output clamps at zero");

    coffee_steam_pid_reset(&state);
    config.kp = 0.0f;
    config.ki = 2.0f;
    config.kd = 0.0f;
    require(coffee_steam_pid_step(&state, &config, 2000000, 139.0f,
            &demand) == 0 && demand == 0.0f,
            "first sample does not integrate before elapsed time exists");
    require(coffee_steam_pid_step(&state, &config, 2500000, 139.0f,
            &demand) == 0 && demand == 1.0f && state.integral == 0.5f,
            "PID output saturates at full duty");
    require(coffee_steam_pid_step(&state, &config, 3000000, 139.0f,
            &demand) == 0 && demand == 1.0f && state.integral == 0.5f,
            "antiwindup holds the integral while saturated in the same direction");
    require(coffee_steam_pid_step(&state, &config, 3600000, 139.0f,
            &demand) == -2,
            "sample gaps beyond 500 ms release the PID update");
    config.target_c = 150.1f;
    require(!coffee_steam_pid_config_valid(&config),
            "raw target validation caps at 150 C");
    puts("PASS steam PID raw target, derivative, saturation, and antiwindup");
    return 0;
}
