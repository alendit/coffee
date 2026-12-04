#include "coffee_text.h"
#include "brew_module.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_error(coffee_brew_module_t *module, const char *error) {
    coffee_text_copy(module->error, sizeof(module->error), error);
}

static bool valid_ops(const coffee_brew_loader_ops_t *ops) {
    return ops != NULL && ops->open != NULL && ops->symbol != NULL &&
        ops->close != NULL && ops->preflight != NULL &&
        ops->allocate != NULL && ops->deallocate != NULL;
}

static void load_symbol(void *handle, const coffee_brew_loader_ops_t *ops,
                        const char *name, void *function, size_t function_size) {
    void *symbol = ops->symbol(ops->context, handle, name);
    if (symbol != NULL && function_size == sizeof(symbol))
        memcpy(function, &symbol, function_size);
}

void coffee_brew_module_init(coffee_brew_module_t *module,
                             const coffee_brew_loader_ops_t *ops) {
    if (module == NULL) return;
    memset(module, 0, sizeof(*module));
    module->ops = ops;
}

bool coffee_brew_module_unload(coffee_brew_module_t *module) {
    if (module == NULL || module->ops == NULL) return false;
    bool ok = true;
    if (module->state != NULL) {
        module->ops->deallocate(module->ops->context, module->state);
        module->state = NULL;
    }
    module->configure = NULL;
    module->reset = NULL;
    module->step = NULL;
    module->state_bytes = 0;
    module->identity[0] = '\0';
    if (module->handle != NULL) {
        void *old = module->handle;
        module->handle = NULL;
        ok = module->ops->close(module->ops->context, old) == 0;
        module->unloads++;
    }
    if (!ok) set_error(module, "module_close_failed");
    return ok;
}

bool coffee_brew_module_replace(coffee_brew_module_t *module,
                                const char *path,
                                const char *identity,
                                const coffee_brew_algorithm_config_t *config) {
    if (module == NULL || !valid_ops(module->ops) || path == NULL ||
        path[0] == '\0' || identity == NULL || config == NULL) return false;
    module->load_attempts++;
    (void)coffee_brew_module_unload(module);
    char reason[64] = { 0 };
    if (!module->ops->preflight(module->ops->context, path, reason,
                                sizeof(reason))) {
        set_error(module, reason[0] == '\0' ? "elf_preflight_failed" : reason);
        return false;
    }
    void *handle = module->ops->open(module->ops->context, path);
    if (handle == NULL) {
        set_error(module, "module_open_failed");
        return false;
    }
    coffee_brew_algorithm_abi_fn abi = NULL;
    coffee_brew_algorithm_state_size_fn state_size = NULL;
    coffee_brew_algorithm_configure_fn configure = NULL;
    coffee_brew_algorithm_reset_fn reset = NULL;
    coffee_brew_algorithm_step_fn step = NULL;
    load_symbol(handle, module->ops, COFFEE_BREW_EXPORT_ABI, &abi, sizeof(abi));
    load_symbol(handle, module->ops, COFFEE_BREW_EXPORT_STATE_SIZE,
                &state_size, sizeof(state_size));
    load_symbol(handle, module->ops, COFFEE_BREW_EXPORT_CONFIGURE,
                &configure, sizeof(configure));
    load_symbol(handle, module->ops, COFFEE_BREW_EXPORT_RESET,
                &reset, sizeof(reset));
    load_symbol(handle, module->ops, COFFEE_BREW_EXPORT_STEP, &step, sizeof(step));
    if (abi == NULL || state_size == NULL || configure == NULL ||
        reset == NULL || step == NULL ||
        abi() != COFFEE_BREW_ALGORITHM_ABI_VERSION) {
        (void)module->ops->close(module->ops->context, handle);
        set_error(module, "module_abi_invalid");
        return false;
    }
    uint32_t bytes = state_size();
    if (bytes == 0 || bytes > COFFEE_BREW_ALGORITHM_STATE_MAX) {
        (void)module->ops->close(module->ops->context, handle);
        set_error(module, "module_state_size_invalid");
        return false;
    }
    void *state = module->ops->allocate(module->ops->context, bytes);
    if (state == NULL) {
        (void)module->ops->close(module->ops->context, handle);
        set_error(module, "module_state_allocation_failed");
        return false;
    }
    memset(state, 0, bytes);
    if (configure(state, config) != 0) {
        module->ops->deallocate(module->ops->context, state);
        (void)module->ops->close(module->ops->context, handle);
        set_error(module, "module_configure_failed");
        return false;
    }
    module->handle = handle;
    module->state = state;
    module->configure = configure;
    module->reset = reset;
    module->step = step;
    module->state_bytes = bytes;
    coffee_text_copy(module->identity, sizeof(module->identity), identity);
    module->load_successes++;
    module->error[0] = '\0';
    return true;
}

bool coffee_brew_module_step(coffee_brew_module_t *module,
                             const coffee_brew_algorithm_config_t *config,
                             const coffee_brew_algorithm_input_t *input,
                             coffee_brew_algorithm_output_t *output) {
    if (output != NULL) memset(output, 0, sizeof(*output));
    if (module == NULL || module->step == NULL || module->state == NULL ||
        config == NULL || input == NULL || output == NULL) return false;
    module->step_calls++;
    if (module->step(module->state, config, input, output) != 0) {
        module->step_failures++;
        memset(output, 0, sizeof(*output));
        set_error(module, "module_step_failed");
        return false;
    }
    if (module->error[0] != '\0' && strcmp(module->error, "module_step_failed") == 0)
        module->error[0] = '\0';
    return true;
}

bool coffee_brew_module_loaded(const coffee_brew_module_t *module) {
    return module != NULL && module->handle != NULL && module->state != NULL &&
        module->step != NULL;
}
