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

// Independent from owner_mux. The ring is detached before taking the
// lifecycle lock or running the sample processor.
void coffee_scale_pipeline_enter(void) {
    portENTER_CRITICAL(&pipeline_mux);
}

void coffee_scale_pipeline_leave(void) {
    portEXIT_CRITICAL(&pipeline_mux);
}
