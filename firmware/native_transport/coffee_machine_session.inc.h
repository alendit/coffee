// Admission and revocation belong to the controller. No interpreter objects,
// callbacks or interpreter locks enter the machine services.
typedef enum {
    MACHINE_ATTACHED,
    MACHINE_BOOT_FAILED,
    MACHINE_PROFILE_MISMATCH,
    MACHINE_START_FAILED,
} machine_attach_result_t;

static machine_attach_result_t coffee_machine_attach(const char *runtime_id,
                                                      const char *profile_revision) {
    if (!coffee_uart.supervisor) return MACHINE_BOOT_FAILED;
    if (!runtime_id[0] ||
        strcmp(profile_revision, coffee_uart.profile_revision) != 0 ||
        (coffee_uart.runtime_id[0] && strcmp(runtime_id, coffee_uart.runtime_id) != 0))
        return MACHINE_PROFILE_MISMATCH;
    if (coffee_uart.runtime_id[0]) return MACHINE_ATTACHED;

    flow_debug_capture_settings_load();
    coffee_data_plane_set_identity(runtime_id, profile_revision,
                                   COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
    state_lock();
    memcpy(coffee_uart.runtime_id, runtime_id, strlen(runtime_id) + 1U);
    const uint32_t generation = coffee_uart.run_generation;
    const bool running = coffee_uart.start_committed;
    state_unlock();
    if (running) {
        // Establish a fresh observation boundary even when the UART run
        // continues across a soft reboot.
        start_stop_input_run(generation);
    }
    if (!coffee_data_plane_start()) {
        state_lock();
        coffee_uart.runtime_id[0] = '\0';
        state_unlock();
        coffee_uart_soft_reset_revoke_stop_input();
        coffee_data_plane_set_identity("", profile_revision,
                                       COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
        return MACHINE_START_FAILED;
    }
    (void)coffee_brew_runtime_start();
    return MACHINE_ATTACHED;
}

static bool coffee_machine_detach(void) {
    if (!coffee_uart.supervisor) return true;
    state_lock();
    coffee_uart.runtime_id[0] = '\0';
    state_unlock();
    coffee_uart_soft_reset_revoke_stop_input();
    control_revoke_all("runtime_soft_reset", "coffee_uart.native_soft_reset_cleanup");
    const coffee_brew_command_t reset = {.kind = COFFEE_BREW_CMD_RESET};
    coffee_brew_command_result_t result = coffee_brew_runtime_command(
        &reset, COFFEE_BREW_COMMAND_WAIT_MS, NULL);
    if (result != COFFEE_BREW_RESULT_OK && result != COFFEE_BREW_RESULT_UNAVAILABLE)
        return false;
    coffee_data_plane_release_pump_control();
    if (!control_commands_settled(COFFEE_PORT_MASK)) return false;

    // Keep partially received stock frames intact. The closed session has no
    // authority, and an in-flight injection must finish before a new open.
    xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY);
    if (!coffee_control_detach(&COFFEE_CONTROL_CORE, &coffee_uart.control_ledger)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return false;
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    state_lock();
    memset(coffee_uart.command_receipts, 0, sizeof(coffee_uart.command_receipts));
    state_unlock();
    coffee_data_plane_set_identity("", coffee_uart.profile_revision,
                                   COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
    return true;
}
