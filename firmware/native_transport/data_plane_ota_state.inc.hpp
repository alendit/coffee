void record_ota_rebooting_frame(const char *transaction_id) {
    portENTER_CRITICAL(&s_lock);
    coffee_update_present(transaction_id);
    portEXIT_CRITICAL(&s_lock);
}

bool sync_file(FILE *file) {
    return file != nullptr && fflush(file) == 0 && fsync(fileno(file)) == 0;
}

coffee_usb_ota_poc_lookup_t usb_ota_poc_lookup_snapshot() {
    portENTER_CRITICAL(&s_lock);
    const auto lookup = coffee_update_slots(nullptr);
    portEXIT_CRITICAL(&s_lock);
    return lookup;
}
