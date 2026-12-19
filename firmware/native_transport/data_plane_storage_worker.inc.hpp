extern "C" void coffee_log_identity(char *runtime, char *profile, char *firmware, char *transport) {
    static_assert(sizeof(s_runtime_id) == 65 && sizeof(s_profile_revision) == 65 &&
                  sizeof(s_firmware_revision) == 128 && sizeof(s_transport_revision) == 48,
                  "capture identity layout");
    portENTER_CRITICAL(&s_lock);
    memcpy(runtime, s_runtime_id, sizeof(s_runtime_id));
    memcpy(profile, s_profile_revision, sizeof(s_profile_revision));
    memcpy(firmware, s_firmware_revision, sizeof(s_firmware_revision));
    memcpy(transport, s_transport_revision, sizeof(s_transport_revision));
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_storage_read(coffee_shot_event_t *out, bool peek) {
    if (!s_shot_event_queue) return false;
    return (peek ? xQueuePeek(s_shot_event_queue, out, 0) :
                   xQueueReceive(s_shot_event_queue, out, 0)) == pdTRUE;
}

extern "C" void coffee_storage_parts(ShotStorage *storage, void **db,
        uint64_t **retry, void **query, void **json, void **buffer, void **writer,
        void **update) {
    static_assert(kShotJobJsonBytes == COFFEE_SHOT_JOB_RESULT_MAX, "query output");
    *db = &storage->db;
    *retry = &storage->retry_at_us;
    *query = &storage->query;
    *json = storage->json;
    *buffer = storage->files.bytes;
    *writer = storage->files.capture;
    *update = storage->files.update;
}

extern "C" bool coffee_queue_take(OtaCommand *command) {
    return s_ota_queue && xQueueReceive(s_ota_queue, command, 0) == pdTRUE;
}

extern "C" int coffee_storage_depth() {
    return s_shot_event_queue ? static_cast<int>(uxQueueMessagesWaiting(s_shot_event_queue)) : -1;
}

extern "C" bool coffee_storage_receive(coffee_shot_request_t *request) {
    return s_shot_job_queue && xQueueReceive(s_shot_job_queue, request, 0) == pdTRUE;
}

extern "C" uint32_t coffee_storage_stack_free() {
    return static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
}
extern "C" void coffee_storage_transition(const char *name) {
    ESP_LOGI(kStorageLogTag, "operation=%s", name);
}
extern "C" void coffee_storage_warning(uint32_t reserve) {
    ESP_LOGW(kStorageLogTag, "stack reserve below %u bytes",
             static_cast<unsigned>(reserve));
}
extern "C" void coffee_storage_wait() { vTaskDelay(pdMS_TO_TICKS(10)); }
