#ifndef COFFEE_STEAM_TEMPERATURE_PID_H
#define COFFEE_STEAM_TEMPERATURE_PID_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float target_c;
    float kp;
    float ki;
    float kd;
} coffee_steam_pid_config_t;

typedef struct {
    uint64_t previous_rx_us;
    float previous_temperature_c;
    float integral;
    float filtered_derivative;
    uint8_t initialized;
} coffee_steam_pid_state_t;

static inline bool coffee_steam_pid_config_valid(
    const coffee_steam_pid_config_t *config) {
    return config != 0 && isfinite(config->target_c) &&
        isfinite(config->kp) && isfinite(config->ki) &&
        isfinite(config->kd) && config->target_c >= 0.0f &&
        config->target_c <= 150.0f && config->kp >= 0.0f &&
        config->kp <= 5.0f && config->ki >= 0.0f && config->ki <= 2.0f &&
        config->kd >= 0.0f && config->kd <= 120.0f;
}

static inline void coffee_steam_pid_reset(coffee_steam_pid_state_t *state) {
    if (state == 0) return;
    state->previous_rx_us = 0;
    state->previous_temperature_c = 0.0f;
    state->integral = 0.0f;
    state->filtered_derivative = 0.0f;
    state->initialized = 0;
}

static inline int coffee_steam_pid_step_filtered(
    coffee_steam_pid_state_t *state,
    const coffee_steam_pid_config_t *config, uint64_t sample_rx_us,
    float temperature_c, float derivative_filter_s, float *demand_out) {
    /* Immutable gains/target are validated by the command admission path. */
    if (state == 0 || demand_out == 0 || config == 0 || sample_rx_us == 0 ||
        !isfinite(temperature_c)) return -1;
    const float error = config->target_c - temperature_c;
    const float proportional = config->kp * error;
    if (!state->initialized) {
        state->previous_rx_us = sample_rx_us;
        state->previous_temperature_c = temperature_c;
        state->integral = 0.0f;
        state->filtered_derivative = 0.0f;
        state->initialized = 1;
        *demand_out = proportional <= 0.0f ? 0.0f :
            proportional >= 1.0f ? 1.0f : proportional;
        return 0;
    }
    if (sample_rx_us <= state->previous_rx_us ||
        sample_rx_us - state->previous_rx_us > 500000ULL) return -2;
    const float dt = (float)(sample_rx_us - state->previous_rx_us) /
                     1000000.0f;
    const float raw_derivative = -(temperature_c -
        state->previous_temperature_c) / dt;
    const float alpha = dt / (derivative_filter_s + dt);
    const float derivative = state->filtered_derivative +
        alpha * (raw_derivative - state->filtered_derivative);
    if (config->ki > 0.0f) {
        float integral_candidate = state->integral + error * dt;
        if (integral_candidate < 0.0f) integral_candidate = 0.0f;
        if (config->ki * integral_candidate > 1.0f)
            integral_candidate = 1.0f / config->ki;
        /* Limit stored heat using PI headroom, before derivative braking.
         * Otherwise a stronger negative D term admits more positive integral
         * until it cancels that braking, then releases it as the rise slows.
         * Always allow an overshoot to unwind the stored heat contribution. */
        const float pi_candidate = proportional +
            config->ki * integral_candidate;
        if (error <= 0.0f || pi_candidate <= 1.0f)
            state->integral = integral_candidate;
    } else {
        state->integral = 0.0f;
    }
    state->previous_rx_us = sample_rx_us;
    state->previous_temperature_c = temperature_c;
    state->filtered_derivative = derivative;
    const float total = proportional + config->ki * state->integral +
        config->kd * derivative;
    *demand_out = total <= 0.0f ? 0.0f : total >= 1.0f ? 1.0f : total;
    return 0;
}

static inline int coffee_steam_pid_step(
    coffee_steam_pid_state_t *state,
    const coffee_steam_pid_config_t *config, uint64_t sample_rx_us,
    float temperature_c, float *demand_out) {
    return coffee_steam_pid_step_filtered(state, config, sample_rx_us,
        temperature_c, 2.0f, demand_out);
}

#endif
