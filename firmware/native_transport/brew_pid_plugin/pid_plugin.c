#include "../brew_algorithm_abi.h"

#include <math.h>
#include <stddef.h>
#include <stdbool.h>

#define BREW_EXPORT __attribute__((visibility("default")))

#if defined(__XTENSA__)
#pragma GCC optimize ("Os")
#endif

typedef struct {
    uint64_t previous_rx_us;
    float previous_temperature_c;
    float integral;
    float filtered_derivative;
    uint8_t initialized;
} brew_pid_state_t;

static float clamp01(float value) {
    if (value < 0.0f) return 0.0f;
    if (value > 1.0f) return 1.0f;
    return value;
}

BREW_EXPORT uint32_t coffee_brew_algorithm_abi_version(void) {
    return COFFEE_BREW_ALGORITHM_ABI_VERSION;
}

BREW_EXPORT uint32_t coffee_brew_algorithm_state_size(void) {
    return (uint32_t)sizeof(brew_pid_state_t);
}

BREW_EXPORT int coffee_brew_algorithm_configure(
    void *state, const coffee_brew_algorithm_config_t *config) {
    if (state == NULL || config == NULL ||
        config->abi_version != COFFEE_BREW_ALGORITHM_ABI_VERSION ||
        config->struct_bytes != sizeof(*config)) {
        return -1;
    }
    for (size_t i = 0; i < sizeof(brew_pid_state_t); ++i) {
        ((uint8_t *)state)[i] = 0;
    }
    return 0;
}

BREW_EXPORT void coffee_brew_algorithm_reset(void *state) {
    brew_pid_state_t *pid = (brew_pid_state_t *)state;
    if (pid == NULL) return;
    pid->previous_rx_us = 0;
    pid->previous_temperature_c = 0.0f;
    pid->integral = 0.0f;
    pid->filtered_derivative = 0.0f;
    pid->initialized = 0;
}

BREW_EXPORT int coffee_brew_algorithm_step(
    void *state, const coffee_brew_algorithm_config_t *config,
    const coffee_brew_algorithm_input_t *input,
    coffee_brew_algorithm_output_t *output) {
    brew_pid_state_t *pid = (brew_pid_state_t *)state;
    if (pid == NULL || config == NULL || input == NULL || output == NULL ||
        input->sample_rx_us == 0 ||
        !isfinite(input->external_feedforward_demand) ||
        !isfinite(input->idle_duty) || input->idle_duty < 0.0f ||
        input->idle_duty > 1.0f ||
        !isfinite(input->previous_total_demand) ||
        !isfinite(input->previous_applied_duty) ||
        input->previous_applied_duty < 0.0f ||
        input->previous_applied_duty > 1.0f) {
        return -1;
    }
    const float target = config->target_temperature_c + config->e_c;
    const float error = target - input->sensor_temperature_c;
    const float ff = input->external_feedforward_demand;
    float derivative = pid->filtered_derivative;
    float proportional = config->kp * error;
    if (!pid->initialized) {
        pid->previous_rx_us = input->sample_rx_us;
        pid->previous_temperature_c = input->sensor_temperature_c;
        pid->integral = 0.0f;
        pid->filtered_derivative = 0.0f;
        pid->initialized = 1;
    } else {
        if (input->sample_rx_us <= pid->previous_rx_us ||
            input->sample_rx_us - pid->previous_rx_us > 500000ULL) {
            return -2;
        }
        float dt = (float)(input->sample_rx_us - pid->previous_rx_us) /
                   1000000.0f;
        float raw_derivative = -(input->sensor_temperature_c -
            pid->previous_temperature_c) / dt;
        float alpha = dt / (2.0f + dt);
        derivative += alpha * (raw_derivative - derivative);
        if (config->ki > 0.0f) {
            float integral_candidate = pid->integral + error * dt;
            if (config->ki * integral_candidate > 1.0f)
                integral_candidate = 1.0f / config->ki;
            if (config->ki * integral_candidate < -1.0f)
                integral_candidate = -1.0f / config->ki;
            /* Include feedforward in heater headroom, but exclude D: stored
             * correction must not accumulate against transient rate action.
             * A signed correction can compensate an excessive flow estimate. */
            const float previous_actual = input->previous_applied_duty;
            const bool previous_high_saturation =
                input->previous_applied_valid &&
                previous_actual >= 0.99999f &&
                input->previous_total_demand > previous_actual + 0.00001f;
            const bool previous_low_saturation =
                input->previous_applied_valid &&
                previous_actual <= 0.00001f &&
                input->previous_total_demand < previous_actual - 0.00001f;
            const float candidate_total = input->idle_duty + proportional +
                config->ki * integral_candidate +
                config->kd * derivative + ff;
            const bool pushes_high =
                (previous_high_saturation || candidate_total > 1.0f) &&
                error > 0.0f;
            const bool pushes_low =
                (previous_low_saturation || candidate_total < 0.0f) &&
                error < 0.0f;
            if (!pushes_high && !pushes_low) {
                pid->integral = integral_candidate;
            } else if (pid->integral * error < 0.0f) {
                /* Always unwind stored correction, even if P alone saturates
                 * the opposite output rail; stop at zero rather than wind up
                 * with the opposite sign while that rail is saturated. */
                pid->integral = pid->integral * integral_candidate > 0.0f ?
                    integral_candidate : 0.0f;
            }
        } else {
            pid->integral = 0.0f;
        }
        pid->previous_rx_us = input->sample_rx_us;
        pid->previous_temperature_c = input->sensor_temperature_c;
        pid->filtered_derivative = derivative;
    }
    output->pid_demand = proportional + config->ki * pid->integral +
        config->kd * pid->filtered_derivative;
    output->feedforward_demand = ff;
    output->total_demand = clamp01(input->idle_duty +
                                   output->pid_demand + ff);
    output->estimated_flow_ml_s = 0.0f;
    return 0;
}
