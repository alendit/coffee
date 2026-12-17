#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The task takes exclusive control of its startup allocation once.
void coffee_brew_task(void *unused);
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
void *coffee_data_plane_take_brew_scratch(void);
#else
void *coffee_boot_take_brew(void);
#endif

#ifdef __cplusplus
}
#endif
