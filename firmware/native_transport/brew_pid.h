#ifndef COFFEE_BREW_PID_H
#define COFFEE_BREW_PID_H

#include <stdint.h>

/* All values use the same SI units as BrewTemperatureService settings. */
typedef struct {
    float target_temperature_c;
    float kp;
    float ki;
    float kd;
    float e_c;
    float flow_ml_s;
} coffee_brew_pid_config_t;

#ifndef ESP_PLATFORM

typedef struct {
    uint64_t sample_rx_us;
    float sensor_temperature_c;
    float external_feedforward_demand;
    float idle_duty;
    float previous_total_demand;
    float previous_applied_duty;
    uint8_t extraction_active;
    uint8_t previous_applied_valid;
} coffee_brew_pid_input_t;

typedef struct {
    float pid_demand;
    float feedforward_demand;
    float total_demand;
    float estimated_flow_ml_s;
} coffee_brew_pid_output_t;

typedef struct {
    uint64_t previous_rx_us;
    float previous_temperature_c;
    float integral;
    float filtered_derivative;
    uint8_t initialized;
} coffee_brew_pid_state_t;

#ifdef __cplusplus
extern "C" {
#endif
void coffee_brew_pid_reset(coffee_brew_pid_state_t *pid);
int coffee_brew_pid_step(coffee_brew_pid_state_t *pid,
    const coffee_brew_pid_config_t *config,
    const coffee_brew_pid_input_t *input,
    coffee_brew_pid_output_t *output);

#ifdef __cplusplus
}
#endif

#endif
#endif
