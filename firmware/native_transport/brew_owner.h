#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The task takes exclusive control of its startup allocation once.
void coffee_brew_task(void *unused);
void *coffee_data_plane_take_brew_scratch(void);

typedef struct {
    uint64_t requested_us;
    uint32_t generation, flow_revision, model_revision, desired_generation;
    uint8_t active_override, shot_active, request_valid;
    char shot_id[33];
} coffee_brew_fence_t;

#ifdef __cplusplus
}
#endif
