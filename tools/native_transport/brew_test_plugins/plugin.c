#include "brew_algorithm_abi.h"

#ifndef BREW_TEST_OUTPUT
#define BREW_TEST_OUTPUT 0.25f
#endif

typedef struct { uint32_t marker; } test_state_t;
#define EXPORT __attribute__((visibility("default")))

EXPORT uint32_t coffee_brew_algorithm_abi_version(void) {
    return COFFEE_BREW_ALGORITHM_ABI_VERSION;
}
EXPORT uint32_t coffee_brew_algorithm_state_size(void) {
    return sizeof(test_state_t);
}
EXPORT int coffee_brew_algorithm_configure(void *state,
    const coffee_brew_algorithm_config_t *config) {
    if (state == 0 || config == 0 ||
        config->abi_version != COFFEE_BREW_ALGORITHM_ABI_VERSION) return -1;
    ((test_state_t *)state)->marker = 1;
    return 0;
}
EXPORT void coffee_brew_algorithm_reset(void *state) {
    if (state != 0) ((test_state_t *)state)->marker = 0;
}
EXPORT int coffee_brew_algorithm_step(void *state,
    const coffee_brew_algorithm_config_t *config,
    const coffee_brew_algorithm_input_t *input,
    coffee_brew_algorithm_output_t *output) {
    if (state == 0 || config == 0 || input == 0 || output == 0) return -1;
    output->pid_demand = BREW_TEST_OUTPUT;
    output->feedforward_demand = 0.0f;
    output->total_demand = BREW_TEST_OUTPUT;
    output->estimated_flow_ml_s = 0.0f;
    return 0;
}
