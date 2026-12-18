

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

bool load_ota_record(StorageJournal &journal) {
    journal.available = coffee_ota_journal_load_detailed(
        "/sd/coffee-ota/journal.0", "/sd/coffee-ota/journal.1",
        &journal.workspace, &journal.diagnostic);
    if (!journal.available) return false;
    journal.slot = journal.diagnostic.selected_slot;
    const auto &selected = journal.selected();
    portENTER_CRITICAL(&s_lock);
    coffee_update_journal(&selected, true);
    portEXIT_CRITICAL(&s_lock);
    return true;
}

coffee_usb_ota_poc_lookup_t usb_ota_poc_lookup_snapshot() {
    portENTER_CRITICAL(&s_lock);
    const auto lookup = coffee_update_slots(nullptr);
    portEXIT_CRITICAL(&s_lock);
    return lookup;
}

void publish_usb_ota_poc_diagnostics(
    const coffee_usb_ota_poc_diagnostics_t *diagnostics) {
    if (diagnostics == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_diagnostics = *diagnostics;
    portEXIT_CRITICAL(&s_lock);
}

void refresh_usb_ota_poc_main_health_diagnostic(uint64_t elapsed_us) {
    (void)coffee_usb_ota_poc_nvs_diagnostic_write("main_health_us", elapsed_us);
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_diagnostics.main_health_us = elapsed_us;
    s_usb_ota_poc_diagnostics.present_mask |= (uint8_t)(1U << 4U);
    portEXIT_CRITICAL(&s_lock);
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
