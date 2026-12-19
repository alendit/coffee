// Platform access for the workspace. Boot installs the immutable profile
// before starting the VM. Read the supervisor and run under the state lock.
bool coffee_workspace_booted(void) { return coffee_uart.supervisor != NULL; }
const char *coffee_workspace_profile(void) { return coffee_uart.profile_revision; }

void coffee_workspace_bind(const char *id) {
    coffee_data_plane_set_identity(id, coffee_uart.profile_revision,
        COFFEE_FIRMWARE_REVISION, COFFEE_TRANSPORT_REVISION);
}
// The caller holds the same control mutex as the signal owner.
void *coffee_workspace_ledger(void) { return &coffee_uart.control_ledger; }
