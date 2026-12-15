#ifndef COFFEE_STEAM_TEMPERATURE_PID_H
#define COFFEE_STEAM_TEMPERATURE_PID_H

#include "brew_pid.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float target_c;
    float kp;
    float ki;
    float kd;
} coffee_steam_pid_config_t;

typedef coffee_brew_pid_state_t coffee_steam_pid_state_t;

static inline void coffee_steam_pid_reset(coffee_steam_pid_state_t *state) {
    coffee_brew_pid_reset(state);
}

#ifdef __cplusplus
extern "C" {
#endif
bool coffee_steam_pid_config_valid(
    const coffee_steam_pid_config_t *config);
int coffee_steam_pid_step_filtered(
    coffee_steam_pid_state_t *state,
    const coffee_steam_pid_config_t *config, uint64_t sample_rx_us,
    float temperature_c, float derivative_filter_s, float *demand_out);
#ifdef __cplusplus
}
#endif

static inline int coffee_steam_pid_step(
    coffee_steam_pid_state_t *state,
    const coffee_steam_pid_config_t *config, uint64_t sample_rx_us,
    float temperature_c, float *demand_out) {
    return coffee_steam_pid_step_filtered(state, config, sample_rx_us,
        temperature_c, 2.0f, demand_out);
}

#endif
