#define _POSIX_C_SOURCE 200809L
#include "brew_module.h"

#include <stdbool.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned allocations;
    unsigned frees;
    unsigned opens;
    unsigned closes;
} test_loader_t;

static void *test_open(void *context, const char *path) {
    test_loader_t *state = context;
    void *handle = dlopen(path, RTLD_NOW);
    if (handle != NULL) state->opens++;
    return handle;
}

static void *test_symbol(void *context, void *handle, const char *name) {
    (void)context;
    return dlsym(handle, name);
}

static int test_close(void *context, void *handle) {
    test_loader_t *state = context;
    int result = dlclose(handle);
    if (result == 0) state->closes++;
    return result;
}

static bool test_preflight(void *context, const char *path,
                           char *reason, size_t capacity) {
    (void)context;
    FILE *file = fopen(path, "rb");
    unsigned char marker[4];
    bool good = file != NULL && fread(marker, 1, sizeof(marker), file) == sizeof(marker) &&
        memcmp(marker, "bad", 3) != 0;
    if (file != NULL) fclose(file);
    if (!good && reason != NULL && capacity != 0)
        snprintf(reason, capacity, "host_test_preflight_failed");
    return good;
}

static void *test_alloc(void *context, size_t bytes) {
    test_loader_t *state = context;
    void *result = calloc(1, bytes);
    if (result != NULL) state->allocations++;
    return result;
}

static void test_free(void *context, void *memory) {
    test_loader_t *state = context;
    if (memory != NULL) state->frees++;
    free(memory);
}

static int copy_file(const char *source, const char *destination) {
    FILE *in = fopen(source, "rb");
    FILE *out = fopen(destination, "wb");
    if (in == NULL || out == NULL) {
        if (in != NULL) fclose(in);
        if (out != NULL) fclose(out);
        return -1;
    }
    unsigned char buffer[4096];
    size_t count;
    int result = 0;
    while ((count = fread(buffer, 1, sizeof(buffer), in)) != 0) {
        if (fwrite(buffer, 1, count, out) != count) result = -1;
    }
    if (ferror(in) || fclose(in) != 0 || fclose(out) != 0) result = -1;
    return result;
}

static void require(bool condition, const char *what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        exit(1);
    }
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const char *plugin_a = argv[1];
    const char *plugin_b = argv[2];
    const char *live_path = argv[3];
    test_loader_t loader = {0};
    coffee_brew_loader_ops_t ops = {
        &loader, test_open, test_symbol, test_close, test_preflight,
        test_alloc, test_free
    };
    coffee_brew_module_t module;
    coffee_brew_module_init(&module, &ops);
    coffee_brew_algorithm_config_t config = {0};
    config.abi_version = COFFEE_BREW_ALGORITHM_ABI_VERSION;
    config.struct_bytes = sizeof(config);
    require(copy_file(plugin_a, live_path) == 0, "install module A");
    bool loaded = coffee_brew_module_replace(&module, live_path, "A", &config);
    if (!loaded) fprintf(stderr, "module A error: %s\n", module.error);
    require(loaded, "load module A");
    coffee_brew_algorithm_input_t input = {0};
    input.sample_rx_us = 1000000;
    input.sensor_temperature_c = 90.0f;
    input.idle_duty = 0.038938f;
    coffee_brew_algorithm_output_t output;
    require(coffee_brew_module_step(&module, &config, &input, &output),
            "execute module A");
    require(output.total_demand > 0.20f && output.total_demand < 0.30f,
            "module A has its distinct output");

    require(coffee_brew_module_unload(&module), "unload A before same-path write");
    require(copy_file(plugin_b, live_path) == 0, "replace bytes at same path");
    require(coffee_brew_module_replace(&module, live_path, "B", &config),
            "load module B after same-path replacement");
    require(coffee_brew_module_step(&module, &config, &input, &output),
            "execute module B");
    require(output.total_demand > 0.70f && output.total_demand < 0.80f,
            "module B code is active at the original path");

    require(coffee_brew_module_unload(&module), "unload B before malformed write");
    FILE *bad = fopen(live_path, "wb");
    require(bad != NULL, "open malformed candidate");
    require(fwrite("bad", 1, 3, bad) == 3 && fclose(bad) == 0,
            "write malformed candidate");
    require(!coffee_brew_module_replace(&module, live_path, "bad", &config),
            "reject malformed candidate");
    require(!coffee_brew_module_loaded(&module), "failure leaves no mapped module");
    require(copy_file(plugin_a, live_path) == 0, "restore a retry candidate");
    require(coffee_brew_module_replace(&module, live_path, "A2", &config),
            "retry after malformed candidate");
    require(coffee_brew_module_step(&module, &config, &input, &output),
            "execute successful retry");
    require(output.total_demand > 0.20f && output.total_demand < 0.30f,
            "retry runs restored A code");
    require(coffee_brew_module_unload(&module), "final unload");
    require(loader.allocations == loader.frees, "module state allocation balance");
    require(loader.opens == loader.closes, "module handle close balance");
    require(module.load_attempts == 4 && module.load_successes == 3 &&
            module.unloads == 3, "lifecycle counters match successful ownership");
    printf("PASS A->B same path, malformed failure/retry, alloc=%u free=%u open=%u close=%u\n",
           loader.allocations, loader.frees, loader.opens, loader.closes);
    return 0;
}
