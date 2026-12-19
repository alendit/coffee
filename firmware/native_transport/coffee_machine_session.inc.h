// Platform access for the workspace. Boot installs the immutable profile
// before starting the VM. Read the supervisor and run under the state lock.
bool coffee_workspace_booted(void) { return coffee_uart.supervisor != NULL; }
const char *coffee_workspace_profile(void) { return coffee_uart.profile_revision; }
bool coffee_workspace_run(uint32_t *generation) {
    *generation = coffee_uart.run_generation;
    return coffee_uart.start_committed;
}

void coffee_workspace_bind(const char *id) {
    coffee_data_plane_set_identity(id, coffee_uart.profile_revision,
        COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
}
void coffee_workspace_begin_run(uint32_t generation) { start_stop_input_run(generation); }
void coffee_workspace_cancel_run(void) { coffee_uart_soft_reset_revoke_stop_input(); }
void coffee_workspace_revoke(void) {
    control_revoke_all("runtime_soft_reset", "coffee_uart.native_soft_reset_cleanup");
}
_Static_assert(COFFEE_BREW_RESULT_OK == 0 && COFFEE_BREW_RESULT_UNAVAILABLE == 3,
               "brew reset receipt");
uint32_t coffee_workspace_reset(void) {
    const coffee_brew_command_t reset = {.kind = COFFEE_BREW_CMD_RESET};
    return coffee_brew_runtime_command(&reset, COFFEE_BREW_COMMAND_WAIT_MS, NULL);
}
// The caller holds the same control mutex as the signal owner.
void *coffee_workspace_ledger(void) { return &coffee_uart.control_ledger; }
