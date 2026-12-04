coffee_log_file_t s_files[COFFEE_LOG_MAX_FILES] = {};
size_t s_file_count = 0;
uint32_t s_telemetry_dropped = 0;
uint32_t s_telemetry_high_water = 0;
uint32_t s_storage_errors = 0;
uint8_t s_storage_state = 0;
char s_storage_error[64] = "starting";
char s_active_name[COFFEE_LOG_NAME_BYTES] = {};
FILE *s_log_file = nullptr;
uint64_t s_active_file_bytes = 0;
uint64_t s_total_log_bytes = 0;
uint32_t s_capture_file_count = 0;
uint32_t s_pruned_files = 0;
uint64_t s_last_flush_at_us = 0;
uint64_t s_last_catalog_at_us = 0;
sdmmc_card_t *s_sd_card = nullptr;
bool s_storage_probe_completed = false;
bool s_storage_stack_measured = false;
bool s_storage_stack_warning_logged = false;

void storage_set_operation(const char *operation, bool report_transition = false) {
    bool changed = false;
    portENTER_CRITICAL(&s_lock);
    changed = strcmp(s_status.storage_operation, operation) != 0;
    coffee_text_copy(s_status.storage_operation, sizeof(s_status.storage_operation),
        operation);
    portEXIT_CRITICAL(&s_lock);
    if (changed && report_transition) {
        ESP_LOGI(kStorageLogTag, "operation=%s", operation);
    }
}

uint32_t storage_sample_stack() {
    const uint32_t minimum_free =
        static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    bool warn = false;
    portENTER_CRITICAL(&s_lock);
    if (!s_storage_stack_measured ||
        minimum_free < s_status.storage_stack_min_free_bytes) {
        s_status.storage_stack_min_free_bytes = minimum_free;
        s_storage_stack_measured = true;
    }
    if (minimum_free < kStorageTaskStackReserveBytes &&
        !s_storage_stack_warning_logged) {
        s_storage_stack_warning_logged = true;
        warn = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (warn) {
        ESP_LOGW(kStorageLogTag, "stack reserve below %u bytes",
                 static_cast<unsigned>(kStorageTaskStackReserveBytes));
    }
    return minimum_free;
}