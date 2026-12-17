// The VM holds no lock needed by UART forwarding. Only a fixed-size
// receipt crosses back to the Rust owner after each synchronous operation.
#include "client_commands.h"

typedef enum {
    MACHINE_ATTACHED = COFFEE_CLIENT_ATTACHED,
    MACHINE_BOOT_FAILED = COFFEE_CLIENT_BOOT_FAILED,
    MACHINE_PROFILE_MISMATCH = COFFEE_CLIENT_PROFILE_MISMATCH,
    MACHINE_START_FAILED = COFFEE_CLIENT_START_FAILED,
} machine_attach_result_t;
_Static_assert(COFFEE_BREW_RESULT_OK == 0 && COFFEE_BREW_RESULT_UNAVAILABLE == 3,
               "brew reset receipt");

static uint8_t client_execute(uint8_t op, const char id[65]) {
    uint32_t generation = 0;
    for (;;) {
        uint32_t receipt = 0;
        switch (op) {
        case COFFEE_CLIENT_CAPTURE: flow_debug_capture_settings_load(); break;
        case COFFEE_CLIENT_SET_ID:
            coffee_data_plane_set_identity(id, coffee_uart.profile_revision,
                COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
            break;
        case COFFEE_CLIENT_INSTALL:
            state_lock();
            generation = coffee_uart.run_generation;
            receipt = coffee_uart.start_committed;
            state_unlock();
            break;
        case COFFEE_CLIENT_BEGIN_RUN: start_stop_input_run(generation); break;
        case COFFEE_CLIENT_START_DATA: receipt = coffee_data_plane_start(); break;
        case COFFEE_CLIENT_START_BREW: receipt = coffee_brew_runtime_start(); break;
        case COFFEE_CLIENT_CANCEL_RUN:
        case COFFEE_CLIENT_INVALIDATE:
            coffee_uart_soft_reset_revoke_stop_input();
            break;
        case COFFEE_CLIENT_REVOKE:
            control_revoke_all("runtime_soft_reset", "coffee_uart.native_soft_reset_cleanup");
            break;
        case COFFEE_CLIENT_RESET: {
            const coffee_brew_command_t reset = {.kind = COFFEE_BREW_CMD_RESET};
            receipt = coffee_brew_runtime_command(&reset, COFFEE_BREW_COMMAND_WAIT_MS, NULL);
            break;
        }
        case COFFEE_CLIENT_RELEASE: coffee_data_plane_release_pump_control(); break;
        case COFFEE_CLIENT_SETTLE: receipt = control_commands_settled(COFFEE_PORT_MASK); break;
        case COFFEE_CLIENT_DRAIN:
            xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY);
            receipt = coffee_control_detach(&COFFEE_CONTROL_CORE, &coffee_uart.control_ledger);
            if (receipt) control_sync_owned_mask_locked();
            xSemaphoreGive(coffee_uart.control_lock);
            break;
        case COFFEE_CLIENT_CLEAR:
            state_lock();
            memset(coffee_uart.command_receipts, 0, sizeof(coffee_uart.command_receipts));
            state_unlock();
            break;
        case COFFEE_CLIENT_ROLLBACK_ID:
        case COFFEE_CLIENT_DROP_ID:
            coffee_data_plane_set_identity("", coffee_uart.profile_revision,
                COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
            break;
        default: return op;
        }
        state_lock();
        op = coffee_client_next(&coffee_uart.client, op, receipt);
        state_unlock();
    }
}

static machine_attach_result_t coffee_machine_attach(const char id[65], const char profile[65]) {
    state_lock();
    uint8_t op = coffee_client_begin(&coffee_uart.client, coffee_uart.supervisor != NULL,
                                     coffee_uart.profile_revision, id, profile);
    state_unlock();
    const uint8_t result = client_execute(op, id);
    return result == COFFEE_CLIENT_DENIED ? MACHINE_START_FAILED : (machine_attach_result_t)result;
}

static bool coffee_machine_detach(void) {
    state_lock();
    uint8_t op = coffee_client_detach(&coffee_uart.client, coffee_uart.supervisor != NULL);
    state_unlock();
    return client_execute(op, NULL) == COFFEE_CLIENT_DETACHED;
}
