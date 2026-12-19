// Hold the owner lock only until coffee_scale_leave.
// These operations run synchronously on the scale manager task.
void coffee_scale_lifecycle_enter(void) {
    portENTER_CRITICAL(&owner_mux);
}

int32_t coffee_scale_tare_enter(void) {
    portENTER_CRITICAL(&owner_mux);
    return BLE_HS_ETIMEOUT;
}

void coffee_scale_leave(void) {
    portEXIT_CRITICAL(&owner_mux);
}
