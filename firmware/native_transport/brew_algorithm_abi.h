#ifndef COFFEE_BREW_ALGORITHM_ABI_H
#define COFFEE_BREW_ALGORITHM_ABI_H

#include <stdint.h>

#define COFFEE_BREW_ALGORITHM_ABI_VERSION 3U
#define COFFEE_BREW_ALGORITHM_STATE_MAX 256U

/* All values use the same SI units as BrewTemperatureService settings. */
typedef struct {
    uint32_t abi_version;
    uint32_t struct_bytes;
    float target_temperature_c;
    float kp;
    float ki;
    float kd;
    float e_c;
    float flow_ml_s;
} coffee_brew_algorithm_config_t;

typedef struct {
    uint64_t sample_rx_us;
    float sensor_temperature_c;
    float external_feedforward_demand;
    float idle_duty;
    float previous_total_demand;
    float previous_applied_duty;
    uint8_t extraction_active;
    uint8_t previous_applied_valid;
    uint8_t reserved[2];
} coffee_brew_algorithm_input_t;

typedef struct {
    float pid_demand;
    float feedforward_demand;
    float total_demand;
    float estimated_flow_ml_s;
} coffee_brew_algorithm_output_t;

typedef uint32_t (*coffee_brew_algorithm_abi_fn)(void);
typedef uint32_t (*coffee_brew_algorithm_state_size_fn)(void);
typedef int (*coffee_brew_algorithm_configure_fn)(
    void *state, const coffee_brew_algorithm_config_t *config);
typedef void (*coffee_brew_algorithm_reset_fn)(void *state);
typedef int (*coffee_brew_algorithm_step_fn)(
    void *state, const coffee_brew_algorithm_config_t *config,
    const coffee_brew_algorithm_input_t *input,
    coffee_brew_algorithm_output_t *output);

/* Required exports from the one trusted native algorithm module. */
#define COFFEE_BREW_EXPORT_ABI "coffee_brew_algorithm_abi_version"
#define COFFEE_BREW_EXPORT_STATE_SIZE "coffee_brew_algorithm_state_size"
#define COFFEE_BREW_EXPORT_CONFIGURE "coffee_brew_algorithm_configure"
#define COFFEE_BREW_EXPORT_RESET "coffee_brew_algorithm_reset"
#define COFFEE_BREW_EXPORT_STEP "coffee_brew_algorithm_step"

#endif
