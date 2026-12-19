extern "C" size_t coffee_data_plane_log_files(coffee_log_file_t *files, size_t capacity) {
    if (files == nullptr || capacity == 0) return 0;
    portENTER_CRITICAL(&s_lock);
    size_t count = s_file_count < capacity ? s_file_count : capacity;
    memcpy(files, s_files, count * sizeof(files[0]));
    portEXIT_CRITICAL(&s_lock);
    return count;
}

extern "C" uint32_t coffee_data_plane_request_log_range(const char *name,
                                                         uint32_t offset,
                                                         uint16_t length) {
    if (!safe_log_name(name) || length == 0 || length > COFFEE_LOG_PAGE_MAX ||
        s_log_queue == nullptr || !catalog_contains(name)) {
        return 0;
    }
    uint32_t id = new_job(2, 1);
    set_job_file(id, name);
    LogRequest request = {};
    request.job_id = id;
    request.offset = offset;
    request.length = length;
    coffee_text_copy(request.name, sizeof(request.name), name);
    if (xQueueSend(s_log_queue, &request, 0) != pdTRUE) {
        set_job(id, 3, "log request queue is full");
    }
    return id;
}

extern "C" bool coffee_query_available() { return s_shot_job_queue != nullptr; }

extern "C" bool coffee_query_send(const coffee_shot_request_t *request) {
    return xQueueSend(s_shot_job_queue, request, 0) == pdTRUE;
}
