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

extern "C" __attribute__((noinline))
bool storage_task_resource_history_batch(bool mounted) {
    ResourceHistoryBuffer *buffer = resource_history_pop();
    if (buffer == nullptr) return false;
    storage_set_operation("resource-history");
    if (!mounted) {
        resource_history_drop("storage is unavailable", true);
    } else {
        const uint64_t write_started = now_us();
        coffee_resource_history_result_t result =
            coffee_resource_history_append(kLogDirectory, buffer->line,
                                           buffer->length);
        const uint64_t write_duration = now_us() - write_started;
        portENTER_CRITICAL(&s_lock);
        s_status.resource_history_last_write_us = write_duration;
        if (write_duration > s_status.resource_history_max_write_us)
            s_status.resource_history_max_write_us = write_duration;
        portEXIT_CRITICAL(&s_lock);
        if (!result.okay) {
            resource_history_drop(result.error, true);
        } else {
            portENTER_CRITICAL(&s_lock);
            ++s_status.resource_history_rows;
            if (result.recovered_tail)
                ++s_status.resource_history_recovered_tails;
            s_status.resource_history_state = 1;
            s_status.resource_history_error[0] = '\0';
            portEXIT_CRITICAL(&s_lock);
            refresh_catalog();
        }
    }
    resource_history_release(buffer);
    return true;
}
