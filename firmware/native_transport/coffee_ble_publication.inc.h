// Lend the live sample or tare state only until coffee_scale_leave.
// All three operations run synchronously on the scale manager task.
coffee_scale_live_t *coffee_scale_enter(uint32_t *state, bool *pending) {
    portENTER_CRITICAL(&owner_mux);
    *state = lifecycle.state;
    *pending = disconnect_pending;
    return &live;
}

coffee_tare_t *coffee_scale_tare_enter(int32_t *timeout) {
    portENTER_CRITICAL(&owner_mux);
    *timeout = BLE_HS_ETIMEOUT;
    return &tare_owner;
}

void coffee_scale_leave(void) {
    portEXIT_CRITICAL(&owner_mux);
}
