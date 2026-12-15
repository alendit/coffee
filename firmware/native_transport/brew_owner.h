#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The startup allocation is handed to exactly one task. The context passed
// to the control callbacks is borrowed only for the duration of that call.
typedef struct {
    void *(*take)(void *wake);
    uint64_t (*begin)(void *);
    bool (*ready)(void *);
    void (*service)(void *);
    void (*cycle)(void *);
    void (*finish)(void *, uint64_t start_us);
    bool (*wait)(void *wake);
} coffee_brew_task_driver_t;
void coffee_brew_task(void *driver);
void *coffee_data_plane_take_brew_scratch(void);

typedef struct {
    uint64_t requested_us;
    uint32_t generation, flow_revision, model_revision, desired_generation;
    uint8_t active_override, shot_active, request_valid;
    char shot_id[33];
} coffee_brew_fence_t;

typedef struct {
    void (*enter)(void *);
    void (*leave)(void *);
    void (*prepare)(void *, coffee_brew_fence_t *);
    bool (*calculate)(void *, const char *shot_id);
    bool (*observe)(void *, coffee_brew_fence_t *);
    void (*publish)(void *);
} coffee_brew_transaction_t;
bool coffee_brew_decide(void *context, const coffee_brew_transaction_t *ops);

#ifdef __cplusplus
}
#endif
