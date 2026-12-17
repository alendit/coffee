#include "control_probe.h"
#include "brew_runtime.h"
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
uint32_t coffee_brew_runtime_epoch(void) { return epoch; }
uint64_t coffee_brew_tick(void) { assert(locked); return clock_us; }
static unsigned pending, wakeups;
static bool stalled, replace_owner;
static void claim(unsigned d, unsigned id, uint32_t lease_ms);
void coffee_data_plane_pump_strength_startup_notify(void) {
    assert(!locked && !pending);
    wakeups++;
}
static bool control_claim_pending_begin(uint8_t mask) {
    assert(!locked && mask != 0 && !pending);
    pending = mask;
    barriers++;
    return true;
}
static bool control_commands_settled(uint8_t mask) {
    assert(!locked && pending == mask);
    drains++;
    if (replace_owner) {
        replace_owner = false;
        assert(coffee_control_service_release(&core, "session", 7, clock_us) == COFFEE_CONTROL_OK);
        claim(0, 7, 500);
    }
    return !stalled;
}
static bool control_claim_pending_end(uint8_t mask) {
    assert(!locked && pending == mask);
    // Opening command admission before publishing the latest mask exposes
    // a window in which raw UART submission bypasses an active owner.
    for (unsigned d = 0; d < 2; ++d)
        assert(((coffee_uart.control_owned_mask >> d) & 1) ==
               coffee_control_direction_enabled(&core, (coffee_direction_t)d));
    pending = 0;
    barriers++;
    return true;
}

#include "brew_renewal_bridge.inc"

static void claim(unsigned d, unsigned id, uint32_t lease_ms) {
    const bool enabled[2] = {d == 0, d == 1};
    coffee_control_descriptor_t descriptors[2] = {0};
    descriptors[d] = (coffee_control_descriptor_t) {
        .length = 5, .header = 0x80, .checksum_end = 3,
        .checksum_offset = 4, .checksum_mask = 0x7f, .hold_us = 10000,
        .editable_mask = {0, 0, 8}
    };
    uint8_t masks[2][64] = {0};
    masks[d][2] = 8;
    assert(coffee_control_service_claim(&core, "session", id, enabled,
        descriptors, masks, clock_us, lease_ms) == COFFEE_CONTROL_OK);
}

static bool unchanged(const control_probe_t *expected) {
    const control_probe_t current = coffee_control_inspect(&core);
    return memcmp(&current, expected, sizeof(current)) == 0;
}

static void setup(void) {
    coffee_control_core_init(&core);
    memset(&coffee_uart, 0, sizeof(coffee_uart));
    takes = gives = barriers = drains = 0;
    locked = change_epoch_on_take = change_epoch_on_give = revoke_on_take = false;
    epoch = 1;
    clock_us = 1000000;
    coffee_uart.control_lock = &core;
    coffee_uart.control_core = &core;
    coffee_uart.control_owned_mask = 1;
    assert(coffee_control_open_with_role(&core, "session", "runtime", "profile",
        1, clock_us, 60000, true) == COFFEE_CONTROL_OK);
    claim(0, 7, 100);
    assert(coffee_control_service_program_window(&core, "session", 7,
        COFFEE_DIR_LCC_TO_GICAR, 250000, 1000000, 400000, 2, 8, clock_us)
        == COFFEE_CONTROL_OK);
}

static void check_short_path(void) {
    assert(!locked && takes == 1 && gives == 1);
    assert(barriers == 0 && drains == 0);
}

static void signal_changes(void) {
    setup();
    // A caller can block behind earlier UART writes. Replacing the same
    // owner during that wait must fence a delayed program and release.
    replace_owner = true;
    assert(!coffee_uart_brew_program("session", 7, epoch, 123, 1000000, 100));
    assert(!replace_owner && !pending && coffee_control_inspect(&core).window_origin == 0);
    replace_owner = true;
    coffee_uart_brew_release("session", 7);
    assert(!replace_owner && !pending && coffee_control_owner_mask(&core, 7) == 1);
    coffee_uart_brew_release("session", 7);
    assert(!coffee_uart.control_owned_mask && !pending);
    stalled = true;
    assert(!coffee_uart_brew_claim("session", 7, epoch));
    assert(!pending && !coffee_control_owner_mask(&core, 7));
    stalled = false;
    assert(coffee_uart_brew_claim("session", 7, epoch));
    assert(coffee_uart.control_owned_mask == 1 && !pending);
    assert(coffee_uart_brew_program("session", 7, epoch, 123, 1000000, 100));
    assert(coffee_control_inspect(&core).window_origin == 123);
    coffee_uart_brew_release("session", 7);
    assert(coffee_uart_brew_button_claim("session", epoch));
    assert(coffee_uart_brew_output_claim("session", epoch));
    assert(coffee_uart_brew_output_program("session", epoch, true, true));
    assert(coffee_uart.control_owned_mask == 3 && !pending);
    assert(!coffee_uart_brew_cleaning_handoff("session", epoch));
    coffee_uart_brew_release("session", COFFEE_BREW_OUTPUT_OWNER_ID);
    assert(wakeups == 1 && coffee_uart.control_owned_mask == 2);
    assert(coffee_uart_brew_cleaning_handoff("session", epoch));
    assert(coffee_control_owner_mask(&core, COFFEE_BREW_OWNER_ID) == 2);
    assert(!pending && barriers == drains * 2);
}

int main(void) {
    signal_changes();
    setup();
    control_probe_t expected = coffee_control_inspect(&core);
    expected.owner_expiry[0] = clock_us + 500000;
    assert(coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(unchanged(&expected));
    assert(coffee_uart.control_owned_mask == 1);

    setup();
    expected = coffee_control_inspect(&core);
    clock_us += 10000;
    expected.lease_expires_us = clock_us + 60000000;
    assert(coffee_uart_brew_session_renew("session", epoch));
    check_short_path();
    assert(unchanged(&expected));

    setup();
    expected = coffee_control_inspect(&core);
    assert(!coffee_uart_brew_renew("other-session", 7, epoch));
    check_short_path();
    assert(unchanged(&expected));

    setup();
    expected = coffee_control_inspect(&core);
    assert(!coffee_uart_brew_renew("session", 8, epoch));
    check_short_path();
    assert(unchanged(&expected));

    setup();
    expected = coffee_control_inspect(&core);
    assert(!coffee_uart_brew_renew("session", 7, epoch + 1));
    assert(takes == 0 && gives == 0);
    assert(unchanged(&expected));

    setup();
    expected = coffee_control_inspect(&core);
    change_epoch_on_take = true;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(unchanged(&expected));

    setup();
    revoke_on_take = true;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(!coffee_control_inspect(&core).session_active && !coffee_control_inspect(&core).owner_expiry[0]);
    assert(coffee_uart.control_owned_mask == 0);

    setup();
    change_epoch_on_give = true;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();

    setup();
    clock_us = coffee_control_inspect(&core).owner_expiry[0];
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(!coffee_control_inspect(&core).owner_expiry[0] && coffee_uart.control_owned_mask == 0);

    setup();
    clock_us = coffee_control_inspect(&core).lease_expires_us;
    assert(!coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(coffee_control_inspect(&core).expired && !coffee_control_inspect(&core).owner_expiry[0]);
    assert(coffee_uart.control_owned_mask == 0);

    setup();
    claim(1, 8, 10);
    clock_us += 10000;
    coffee_uart.control_owned_mask = 3;
    assert(coffee_uart_brew_renew("session", 7, epoch));
    check_short_path();
    assert(!coffee_control_inspect(&core).owner_expiry[1] && coffee_uart.control_owned_mask == 1);

    setup();
    for (unsigned i = 0; i < 10000; ++i) {
        assert(coffee_uart_brew_renew("session", 7, epoch));
        clock_us += 1000;
    }
    assert(takes == 10000 && gives == takes && barriers == 0 && drains == 0);
    assert(coffee_control_inspect(&core).window_origin == 250000);
    printf("PASS renewal: one lock, zero barriers/drains; queued commands, "
           "expiry, revoke, epoch races, unchanged duty; 10000 renewals\n");
    return 0;
}
