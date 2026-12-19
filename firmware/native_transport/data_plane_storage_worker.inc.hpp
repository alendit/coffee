extern "C" __attribute__((noinline))
bool storage_capture(ShotStorage &storage, bool mounted) {
    auto &files = storage.files;
    coffee_capture_record_t record = {};
    if (!coffee_uart_storage_pop(&record)) return false;
    if (mounted) {
        storage_set_operation("capture-write");
        write_record(record, files);
    }
    return true;
}

extern "C" bool coffee_storage_read(coffee_shot_event_t *out, bool peek) {
    if (!s_shot_event_queue) return false;
    return (peek ? xQueuePeek(s_shot_event_queue, out, 0) :
                   xQueueReceive(s_shot_event_queue, out, 0)) == pdTRUE;
}

extern "C" void coffee_storage_parts(ShotStorage *storage, void **db,
        uint64_t **retry, void **query, void **json, void **buffer) {
    static_assert(kShotJobJsonBytes == COFFEE_SHOT_JOB_RESULT_MAX, "query output");
    *db = &storage->db;
    *retry = &storage->retry_at_us;
    *query = &storage->query;
    *json = storage->json;
    *buffer = storage->files.bytes;
}

extern "C" int coffee_storage_depth() {
    return s_shot_event_queue ? static_cast<int>(uxQueueMessagesWaiting(s_shot_event_queue)) : -1;
}

extern "C" bool coffee_storage_receive(coffee_shot_request_t *request) {
    return s_shot_job_queue && xQueueReceive(s_shot_job_queue, request, 0) == pdTRUE;
}

extern "C" void coffee_storage_operation(const char *name) {
    storage_set_operation(name);
}

extern "C" void coffee_storage_flush() { flush_log(); }
extern "C" void coffee_storage_sample() { storage_sample_stack(); }
extern "C" void coffee_storage_wait() { vTaskDelay(pdMS_TO_TICKS(10)); }

extern "C" __attribute__((noinline))
bool storage_task_log_batch(bool mounted) {
    LogRequest request = {};
    if (s_log_queue == nullptr ||
        xQueueReceive(s_log_queue, &request, 0) != pdTRUE) return false;
    storage_set_operation("log-range");
    if (mounted) {
        complete_log_request(request);
    } else {
        set_job(request.job_id, 3, "storage is unavailable");
    }
    return true;
}
