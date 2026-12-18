extern "C" bool coffee_data_plane_job(uint32_t job_id, coffee_data_job_t *job) {
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_job_read(job_id, job);
    portEXIT_CRITICAL(&s_lock);
    return found;
}

extern "C" bool coffee_data_plane_job_payload(
    uint32_t job_id, uint32_t offset, uint8_t *bytes, uint16_t capacity,
    uint16_t *length, uint16_t *total_length) {
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_job_page(job_id, offset, bytes, capacity, length, total_length);
    portEXIT_CRITICAL(&s_lock);
    return found;
}

extern "C" bool coffee_data_plane_usb_ota_poc_status(
    coffee_usb_ota_poc_lookup_t *lookup,
    coffee_usb_ota_poc_record_t *record) {
    if (lookup == nullptr || record == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *lookup = coffee_update_slots(record);
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_usb_ota_poc_diagnostics(
    coffee_usb_ota_poc_diagnostics_t *diagnostics) {
    if (diagnostics == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    coffee_update_diagnostics(diagnostics);
    portEXIT_CRITICAL(&s_lock);
    return true;
}

static bool dual_slot_ota_status(const char *transaction_id,
                                 coffee_ota_upload_status_t *status) {
    coffee_usb_ota_poc_record_t record = {};
    coffee_usb_ota_poc_upload_t upload = {};
    portENTER_CRITICAL(&s_lock);
    const auto lookup = coffee_update_slots(&record);
    bool failed = false;
    uint32_t durable = 0;
    const bool receiving = coffee_receive_snapshot(&upload, &durable, &failed);
    portEXIT_CRITICAL(&s_lock);
    return lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT &&
        coffee_update_dual_status(&record, transaction_id,
            receiving ? &upload : nullptr, durable, failed, status);
}

extern "C" bool coffee_data_plane_ota_status(
    const char *transaction_id, coffee_ota_upload_status_t *status) {
    if (status == nullptr) return false;
    const coffee_usb_ota_poc_lookup_t poc_lookup = usb_ota_poc_lookup_snapshot();
    if (poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT) {
        return dual_slot_ota_status(transaction_id, status);
    }
    if (poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_ABSENT) return false;
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_update_slots(nullptr) == COFFEE_USB_OTA_POC_LOOKUP_ABSENT &&
        coffee_update_status(transaction_id, status);
    portEXIT_CRITICAL(&s_lock);
    return found;
}
