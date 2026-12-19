// Platform substitutions shared by the VM handoff and worker replays.
// The production boot adapter installs the same handles used by the session.
#include <string.h>

static bool no_profile, no_memory, no_events, no_task, run_early;
static unsigned boot_mutexes, fail_mutex, boot_claims, boot_releases, launches;
static uint32_t occupied, reserved;
static bool boot_locks[3], boot_events;

static bool coffee_machine_profile_load(coffee_uart_config_t ports[2], char revision[65]) {
    if (no_profile) return false;
    ports[0].id = 0;
    ports[1].id = 1;
    strcpy(revision, "profile");
    return true;
}
static void *heap_caps_calloc(size_t count, size_t bytes, unsigned caps) {
    assert(count == 1 && bytes == coffee_control_core_bytes && bytes <= sizeof(core));
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return no_memory ? NULL : &core;
}
static bool *xEventGroupCreate(void) {
    return no_events ? NULL : &boot_events;
}
static bool *xSemaphoreCreateMutex(void) {
    if (fail_mutex && --fail_mutex == 0) return NULL;
    assert(boot_mutexes < 3);
    return &boot_locks[boot_mutexes++];
}

static bool coffee_machine_uart_reserve_native(uint32_t mask) {
    ++boot_claims;
    assert(coffee_uart.control_core && coffee_uart.control_lock && coffee_uart.control_events);
    assert(coffee_uart.tx_locks[0] && coffee_uart.tx_locks[1]);
    return coffee_owner_claim_mask(reserved, occupied, mask, COFFEE_PORT_MASK, &reserved);
}
static void coffee_machine_uart_release_native(uint32_t mask) {
    assert(reserved == mask && !coffee_uart.supervisor);
    ++boot_releases;
    reserved = 0;
}

static int boot_task(void (*task)(void *), const char *name, int bytes,
                     void *arg, int priority, void **handle, int affinity, int caps) {
    assert(reserved == COFFEE_PORT_MASK && task == coffee_uart_supervisor_task);
    assert(name && bytes == COFFEE_SUPERVISOR_STACK_BYTES && priority == ESP_TASKD_EVENT_PRIO);
    assert(!arg && affinity == tskNO_AFFINITY && caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(!*handle);
    *handle = &launches;
    ++launches;
    if (no_task) return 0;
    if (run_early) task(arg);
    return pdPASS;
}

#define xTaskCreatePinnedToCoreWithCaps boot_task
#include "coffee_uart_boot.inc.h"
#undef xTaskCreatePinnedToCoreWithCaps
