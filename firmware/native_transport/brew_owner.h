#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The task takes exclusive control of its startup allocation once.
void coffee_brew_task(void *unused);
void *coffee_data_plane_take_brew_scratch(void);

#ifdef __cplusplus
}
#endif
