

bool valid_ota_id(const char *value) {
    return coffee_update_id(value, nullptr);
}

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

bool enqueue_ota(OtaCommand *command) {
    if (s_ota_queue == nullptr || command == nullptr) return false;
    command->job_id = new_job(
        command->kind == kOtaCommandCandidateRestore ? 3 : 4, 1);
    if (command->job_id == 0) return false;
    if (xQueueSend(s_ota_queue, command, 0) != pdTRUE) {
        set_job(command->job_id, 3, "native OTA queue is full");
        return false;
    }
    return true;
}
