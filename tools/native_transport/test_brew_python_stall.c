#define _POSIX_C_SOURCE 200809L
#include "brew_module.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    const char *path;
    unsigned allocations;
    unsigned frees;
    volatile unsigned steps;
    coffee_brew_module_t module;
    coffee_brew_algorithm_config_t config;
} fixture_t;

static void *module_open(void *context, const char *path) {
    (void)context;
    return dlopen(path, RTLD_NOW);
}

static void *module_symbol(void *context, void *handle, const char *name) {
    (void)context;
    return dlsym(handle, name);
}

static int module_close(void *context, void *handle) {
    (void)context;
    return dlclose(handle);
}

static bool preflight(void *context, const char *path,
                      char *reason, size_t capacity) {
    (void)context;
    (void)reason;
    (void)capacity;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    bool valid = fseek(file, 0, SEEK_END) == 0 && ftell(file) > 0;
    fclose(file);
    return valid;
}

static void *allocate_state(void *context, size_t size) {
    fixture_t *fixture = context;
    void *memory = calloc(1, size);
    if (memory != NULL) fixture->allocations++;
    return memory;
}

static void free_state(void *context, void *memory) {
    fixture_t *fixture = context;
    if (memory != NULL) fixture->frees++;
    free(memory);
}

static void *native_brew_task(void *context) {
    fixture_t *fixture = context;
    for (unsigned index = 1; index <= 8; ++index) {
        coffee_brew_algorithm_input_t input = {0};
        input.sample_rx_us = 1000000ULL + (uint64_t)index * 100000ULL;
        input.sensor_temperature_c = 93.0f + (float)index * 0.1f;
        input.extraction_active = 1;
        coffee_brew_algorithm_output_t output = {0};
        if (!coffee_brew_module_step(&fixture->module, &fixture->config,
                &input, &output)) return (void *)1;
        __atomic_add_fetch(&fixture->steps, 1U, __ATOMIC_RELEASE);
        struct timespec cadence = { 0, 10000000 };
        nanosleep(&cadence, NULL);
    }
    return NULL;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    fixture_t fixture = {0};
    fixture.path = argv[1];
    coffee_brew_loader_ops_t ops = {
        &fixture, module_open, module_symbol, module_close,
        preflight, allocate_state, free_state
    };
    coffee_brew_module_init(&fixture.module, &ops);
    fixture.config.abi_version = COFFEE_BREW_ALGORITHM_ABI_VERSION;
    fixture.config.struct_bytes = sizeof(fixture.config);
    fixture.config.target_temperature_c = 94.0f;
    fixture.config.kp = 0.2f;
    fixture.config.ki = 0.07f;
    fixture.config.kd = 12.0f;
    fixture.config.e_c = 10.0f;
    fixture.config.flow_ml_s = 2.0f;
    if (!coffee_brew_module_replace(&fixture.module, fixture.path, "pid", 
                                   &fixture.config)) return 3;
    pthread_t task;
    if (pthread_create(&task, NULL, native_brew_task, &fixture) != 0) return 4;
    /* The caller blocks without servicing the algorithm. This is a liveness
       witness, not a deadline assertion about the host OS thread scheduler. */
    void *result = NULL;
    if (pthread_join(task, &result) != 0 || result != NULL) return 5;
    unsigned total = __atomic_load_n(&fixture.steps, __ATOMIC_ACQUIRE);
    if (total != 8) return 6;
    if (!coffee_brew_module_unload(&fixture.module)) return 7;
    if (fixture.allocations != fixture.frees) return 8;
    printf("PASS native plugin advanced %u steps while caller blocked\n", total);
    return 0;
}
