#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_LAUNCH_BEGIN 0U
#define COFFEE_LAUNCH_BATCH 1U
#define COFFEE_LAUNCH_MUTEX 2U
#define COFFEE_LAUNCH_CREATE 3U
#define COFFEE_LAUNCH_DELETE_MUTEX 4U
#define COFFEE_LAUNCH_FREE_BATCH 5U
#define COFFEE_LAUNCH_FAILED 6U
#define COFFEE_LAUNCH_READY 7U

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
