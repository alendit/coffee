// Platform substitutions shared by the two Rust manager replays.
#include "bookoo_scale_lifecycle.h"
#include "shot_store.h"
static int owner_mux;
static coffee_scale_lifecycle_t lifecycle;
static coffee_tare_t tare_owner;
static bool disconnect_pending;
static coffee_scale_live_t live;
static unsigned signals;
#define BLE_HS_ETIMEOUT 13
#define portENTER_CRITICAL(lock) do { assert(!*(lock)); *(lock) = 1; } while (0)
#define portEXIT_CRITICAL(lock) do { assert(*(lock)); *(lock) = 0; } while (0)
#include "coffee_ble_publication.inc.h"
uint8_t coffee_wake_phase(void) { assert(!owner_mux); return COFFEE_SHOT_LIVE_MACHINE; }
bool coffee_wake_ready(void) { assert(!owner_mux); return true; }
void coffee_wake_give(void) { assert(!owner_mux); ++signals; }
void coffee_wake_take(int32_t timeout) { (void)timeout; assert(!owner_mux); }
