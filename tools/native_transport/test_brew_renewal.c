#include "control_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define pdTRUE 1
#define portMAX_DELAY (-1)
static coffee_control_core_t core;
static struct {
    void *control_lock;
    coffee_control_core_t *control_core;
    uint8_t control_owned_mask, startup_prime_monitor_mask;
} coffee_uart;
#define COFFEE_CONTROL_CORE (*coffee_uart.control_core)
static unsigned takes, gives, barriers, drains;
static bool locked, change_epoch_on_take, change_epoch_on_give;
static bool revoke_on_take;
static uint32_t epoch = 1;
static uint64_t clock_us;
static void state_lock(void) { assert(locked); }
static void state_unlock(void) { assert(locked); }
static int xSemaphoreTake(void *mutex, int timeout) {
    assert(mutex == coffee_uart.control_lock && timeout == portMAX_DELAY);
    assert(!locked);
    locked = true;
    takes++;
    if (change_epoch_on_take) epoch++;
    if (revoke_on_take) coffee_control_close(&core, "session");
    return pdTRUE;
}
static void xSemaphoreGive(void *mutex) {
    assert(mutex == coffee_uart.control_lock && locked);
    gives++;
    locked = false;
    if (change_epoch_on_give) epoch++;
}
static uint32_t coffee_brew_runtime_epoch(void) { return epoch; }
static int64_t esp_timer_get_time(void) { assert(locked); return clock_us; }
/* Model a generated UART command which cannot drain. Renew must not consult
 * either hook. These also reproduce the previous bridge's unnecessary wait. */
static bool __attribute__((unused)) brew_pending_begin(uint8_t mask) {
    assert(mask != 0);
    barriers++;
    drains++;
    return false;
}
static bool __attribute__((unused)) brew_pending_clear(uint8_t mask) {
    assert(mask != 0);
    barriers++;
    return true;
}

#include "brew_renewal_bridge.inc"

static void setup(void) {
    memset(&core, 0, sizeof(core));
    memset(&coffee_uart, 0, sizeof(coffee_uart));
    takes = gives = barriers = drains = 0;
    locked = change_epoch_on_take = change_epoch_on_give = revoke_on_take = false;
    epoch = 1;
    clock_us = 1000000;
    coffee_uart.control_lock = &core;
    coffee_uart.control_core = &core;
    coffee_uart.control_owned_mask = 1;
    core.session.active = true;
    core.session.service_session = true;
    strcpy(core.session.session_id, "session");
    core.session.lease_expires_us = clock_us + 60000000;
    core.service_mode = true;
    core.service_descriptor_set[0] = true;
    coffee_control_owner_t *owner = &core.owners[0];
    owner->active = true;
    owner->owner_id = 7;
    owner->token = 123;
    owner->lease_expires_us = clock_us + 100000;
    owner->enabled[0] = true;
    owner->masks[0][2] = 0x08;
    owner->programs[0].active = true;
    owner->programs[0].kind = COFFEE_CONTROL_PROGRAM_WINDOW;
    owner->programs[0].generation = 5;
    owner->programs[0].data.window.origin_us = 250000;
    owner->programs[0].data.window.period_us = 1000000;
    owner->programs[0].data.window.on_us = 400000;
}

static void check_short_path(void) {
    assert(!locked && takes == 1 && gives == 1);
    assert(barriers == 0 && drains == 0);
}

int main(void) {
    setup();
    coffee_control_core_t expected = core;
    expected.owners[0].lease_expires_us = clock_us + 500000;
    assert(coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(memcmp(&core, &expected, sizeof(core)) == 0);
    assert(coffee_uart.control_owned_mask == 1);

    setup();
    expected = core;
    clock_us += 10000;
    expected.session.lease_expires_us = clock_us + 60000000;
    assert(coffee_uart_brew_session_renew("session", epoch));
    check_short_path();
    assert(memcmp(&core, &expected, sizeof(core)) == 0);

    setup();
    expected = core;
    assert(!coffee_uart_brew_renew("other-session", 7, epoch));
    check_short_path();
    assert(memcmp(&core, &expected, sizeof(core)) == 0);

    setup();
    expected = core;
    assert(!coffee_uart_brew_renew("session", 8, epoch));
    check_short_path();
    assert(memcmp(&core, &expected, sizeof(core)) == 0);

    setup();
    expected = core;
    assert(!coffee_uart_brew_renew("session", 7, epoch + 1));
    assert(takes == 0 && gives == 0);
    assert(memcmp(&core, &expected, sizeof(core)) == 0);

    setup();
    expected = core;
    change_epoch_on_take = true;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(memcmp(&core, &expected, sizeof(core)) == 0);

    setup();
    revoke_on_take = true;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(!core.session.active && !core.owners[0].active);
    assert(coffee_uart.control_owned_mask == 0);

    setup();
    change_epoch_on_give = true;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();

    setup();
    clock_us = core.owners[0].lease_expires_us;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(!core.owners[0].active && coffee_uart.control_owned_mask == 0);

    setup();
    clock_us = core.session.lease_expires_us;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(core.session.expired && !core.owners[0].active);
    assert(coffee_uart.control_owned_mask == 0);

    setup();
    core.owners[1] = core.owners[0];
    core.owners[1].owner_id = 8;
    core.owners[1].enabled[0] = false;
    core.owners[1].enabled[1] = true;
    core.owners[1].lease_expires_us = clock_us;
    core.service_descriptor_set[1] = true;
    coffee_uart.control_owned_mask = 3;
    assert(coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(!core.owners[1].active && coffee_uart.control_owned_mask == 1);

    setup();
    for (unsigned i = 0; i < 10000; ++i) {
        assert(coffee_uart_brew_renew("session", 7, epoch));
        clock_us += 1000;
    }
    assert(takes == 10000 && gives == takes && barriers == 0 && drains == 0);
    assert(core.owners[0].programs[0].data.window.origin_us == 250000);
    printf("PASS renewal: one lock, zero barriers/drains; queued commands, "
           "expiry, revoke, epoch races, unchanged duty; 10000 renewals\n");
    return 0;
}
