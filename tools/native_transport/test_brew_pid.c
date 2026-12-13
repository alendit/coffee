#include "brew_pid.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>

static void check_trace(const coffee_brew_pid_config_t *config) {
    coffee_brew_pid_state_t state = {0};
    coffee_brew_pid_input_t input = {
        .sample_rx_us = 1000000, .sensor_temperature_c = 95.0f,
        .external_feedforward_demand = 0.25f, .idle_duty = 0.038938f,
        .extraction_active = 1,
    };
    coffee_brew_pid_output_t output = {0};
    assert(coffee_brew_pid_step(&state, config, &input, &output) == 0);
    assert(fabsf(output.pid_demand - 1.8f) < 1e-5f);
    assert(output.feedforward_demand == 0.25f && output.total_demand == 1.0f);

    input.sample_rx_us += 100000;
    input.sensor_temperature_c = 95.5f;
    input.external_feedforward_demand = 0.5f;
    assert(coffee_brew_pid_step(&state, config, &input, &output) == 0);
    assert(output.pid_demand < 0.0f && output.feedforward_demand == 0.5f);
    assert(output.total_demand == 0.0f);

    input.sample_rx_us += 100000;
    input.sensor_temperature_c = 96.0f;
    input.extraction_active = 0;
    input.external_feedforward_demand = 0.0f;
    assert(coffee_brew_pid_step(&state, config, &input, &output) == 0);
    assert(output.pid_demand != 0.0f && output.feedforward_demand == 0.0f);
    assert(output.estimated_flow_ml_s == 0.0f);

    input.sample_rx_us += 500001;
    assert(coffee_brew_pid_step(&state, config, &input, &output) == -2);
    coffee_brew_pid_reset(&state);
    assert(coffee_brew_pid_step(&state, config, &input, &output) == 0);
    assert(fabsf(output.pid_demand - 1.6f) < 1e-5f);
}

static void check_antiwindup(void) {
    const coffee_brew_pid_config_t config = {
        .target_temperature_c = 99, .kp = 0.1f, .ki = 0.6f,
        .e_c = 1, .flow_ml_s = 2,
    };
    coffee_brew_pid_state_t state = {0};
    coffee_brew_pid_input_t input = {
        .sample_rx_us = 2000000, .sensor_temperature_c = 99,
        .external_feedforward_demand = 0.7f, .idle_duty = 0.038938f,
        .extraction_active = 1,
    };
    coffee_brew_pid_output_t output = {0};
    assert(coffee_brew_pid_step(&state, &config, &input, &output) == 0);
    input.sample_rx_us += 500000;
    assert(coffee_brew_pid_step(&state, &config, &input, &output) == 0);
    /* Feedforward consumes the headroom needed by the integral candidate. */
    assert(fabsf(output.pid_demand - 0.1f) < 1e-6f);

    coffee_brew_pid_reset(&state);
    input.sample_rx_us += 500000;
    input.external_feedforward_demand = 0.1f;
    assert(coffee_brew_pid_step(&state, &config, &input, &output) == 0);
    input.sample_rx_us += 500000;
    /* Quantization inside the duty range still allows integration. */
    input.previous_total_demand = 0.23904f;
    input.previous_applied_duty = 0.239f;
    input.previous_applied_valid = 1;
    assert(coffee_brew_pid_step(&state, &config, &input, &output) == 0);
    assert(fabsf(output.pid_demand - 0.4f) < 1e-5f);
}

static void *run_pid(void *settings) {
    check_trace(settings);
    check_antiwindup();
    return NULL;
}

int main(void) {
    coffee_brew_pid_config_t config;
    assert(fread(&config, sizeof(config), 1, stdin) == 1 && getchar() == EOF);
    /* Once the task has its settings, the caller can block for the full trace. */
    pthread_t task;
    assert(pthread_create(&task, NULL, run_pid, &config) == 0);
    assert(pthread_join(task, NULL) == 0);
    return 0;
}
