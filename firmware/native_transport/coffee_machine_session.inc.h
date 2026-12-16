// Admission and revocation belong to the controller. No interpreter objects,
// callbacks or interpreter locks enter the machine services.
typedef enum {
    MACHINE_ATTACHED,
    MACHINE_BOOT_FAILED,
    MACHINE_PROFILE_MISMATCH,
    MACHINE_START_FAILED,
} machine_attach_result_t;

// Rust decides admission, rollback and revocation. These operations
// exchange bounded copies and hold a lock only over the local projection.
typedef struct { char id[65], profile[65]; } coffee_client_snapshot_t;
extern machine_attach_result_t coffee_machine_attach(const char id[65], const char profile[65]);
extern bool coffee_machine_detach(void);

bool coffee_client_booted(void) { return coffee_uart.supervisor != NULL; }

void coffee_client_snapshot(coffee_client_snapshot_t *out) {
    state_lock();
    memcpy(out->id, coffee_uart.runtime_id, sizeof(out->id));
    memcpy(out->profile, coffee_uart.profile_revision, sizeof(out->profile));
    state_unlock();
}

void coffee_client_load_capture(void) { flow_debug_capture_settings_load(); }
void coffee_client_identity(const char id[65]) {
    coffee_data_plane_set_identity(id, coffee_uart.profile_revision,
                                   COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
}
bool coffee_client_install(const char id[65], uint32_t *generation) {
    state_lock();
    memcpy(coffee_uart.runtime_id, id, sizeof(coffee_uart.runtime_id));
    *generation = coffee_uart.run_generation;
    const bool running = coffee_uart.start_committed;
    state_unlock();
    return running;
}
void coffee_client_begin_run(uint32_t generation) { start_stop_input_run(generation); }
void coffee_client_invalidate(void) { coffee_uart_soft_reset_revoke_stop_input(); }
void coffee_client_revoke(void) {
    control_revoke_all("runtime_soft_reset", "coffee_uart.native_soft_reset_cleanup");
}
_Static_assert(COFFEE_BREW_RESULT_OK == 0 && COFFEE_BREW_RESULT_UNAVAILABLE == 3, "brew reset receipt");
uint32_t coffee_client_reset(void) {
    const coffee_brew_command_t reset = {.kind = COFFEE_BREW_CMD_RESET};
    return coffee_brew_runtime_command(&reset, COFFEE_BREW_COMMAND_WAIT_MS, NULL);
}
bool coffee_client_settled(void) { return control_commands_settled(COFFEE_PORT_MASK); }
bool coffee_client_drop_control(void) {
    xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY);
    const bool detached = coffee_control_detach(&COFFEE_CONTROL_CORE, &coffee_uart.control_ledger);
    if (detached) control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return detached;
}
void coffee_client_clear_receipts(void) {
    state_lock();
    memset(coffee_uart.command_receipts, 0, sizeof(coffee_uart.command_receipts));
    state_unlock();
}
