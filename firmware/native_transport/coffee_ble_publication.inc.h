// Hold the owner lock only until coffee_scale_leave.
// These operations run synchronously on the scale manager task.
void coffee_scale_lifecycle_enter(void) {
    portENTER_CRITICAL(&owner_mux);
}

coffee_tare_t *coffee_scale_tare_enter(int32_t *timeout) {
    portENTER_CRITICAL(&owner_mux);
    *timeout = BLE_HS_ETIMEOUT;
    return &tare_owner;
}

void coffee_scale_leave(void) {
    portEXIT_CRITICAL(&owner_mux);
}
