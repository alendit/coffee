#ifndef COFFEE_BREW_MODULE_H
#define COFFEE_BREW_MODULE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "brew_algorithm_abi.h"

typedef struct {
    void *context;
    void *(*open)(void *context, const char *path);
    void *(*symbol)(void *context, void *handle, const char *name);
    int (*close)(void *context, void *handle);
    bool (*preflight)(void *context, const char *path,
                      char *reason, size_t reason_capacity);
    void *(*allocate)(void *context, size_t bytes);
    void (*deallocate)(void *context, void *memory);
} coffee_brew_loader_ops_t;

typedef struct {
    const coffee_brew_loader_ops_t *ops;
    void *handle;
    void *state;
    coffee_brew_algorithm_configure_fn configure;
    coffee_brew_algorithm_reset_fn reset;
    coffee_brew_algorithm_step_fn step;
    char identity[65];
    char error[64];
    uint32_t load_attempts;
    uint32_t load_successes;
    uint32_t unloads;
    uint32_t step_calls;
    uint32_t step_failures;
    uint32_t state_bytes;
} coffee_brew_module_t;

void coffee_brew_module_init(coffee_brew_module_t *module,
                             const coffee_brew_loader_ops_t *ops);
bool coffee_brew_module_replace(coffee_brew_module_t *module,
                                const char *path,
                                const char *identity,
                                const coffee_brew_algorithm_config_t *config);
bool coffee_brew_module_unload(coffee_brew_module_t *module);
bool coffee_brew_module_step(coffee_brew_module_t *module,
                             const coffee_brew_algorithm_config_t *config,
                             const coffee_brew_algorithm_input_t *input,
                             coffee_brew_algorithm_output_t *output);
bool coffee_brew_module_loaded(const coffee_brew_module_t *module);

#endif
