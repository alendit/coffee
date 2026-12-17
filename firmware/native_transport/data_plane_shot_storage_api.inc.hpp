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

extern "C" uint32_t coffee_data_plane_shot_submit(
    const coffee_shot_request_t *request) {
    if (request == nullptr || s_shot_job_queue == nullptr) return 0;
    const uint8_t admitted_kind = coffee_query_admit(request);
    if (!admitted_kind) return 0;
    const uint8_t job_kind = admitted_kind == COFFEE_QUERY_RECIPE ? kJobRecipe : kJobShot;
    coffee_shot_request_t queued = *request;
    queued.job_id = new_job(job_kind, 1);
    queued.submitted_at_us = now_us();
    const bool stop_learning_request = admitted_kind == COFFEE_QUERY_STOP;
    const bool temperature_learning_request = admitted_kind == COFFEE_QUERY_TEMPERATURE;
    if (stop_learning_request) {
        portENTER_CRITICAL(&s_lock);
        const bool admitted = coffee_stop_learning_pending_begin(
            &s_stop_learning_outstanding);
        s_stop_learning_pending = coffee_stop_learning_pending(
            s_stop_learning_outstanding);
        if (admitted) s_stop_learning_error[0] = '\0';
        portEXIT_CRITICAL(&s_lock);
        if (!admitted) {
            set_job(queued.job_id, 3, "stop learning pending counter exhausted");
            portENTER_CRITICAL(&s_lock);
            coffee_text_copy(s_stop_learning_error, sizeof(s_stop_learning_error),
                "stop learning pending counter exhausted");
            portEXIT_CRITICAL(&s_lock);
            return queued.job_id;
        }
    }
    if (temperature_learning_request) {
        portENTER_CRITICAL(&s_lock);
        const bool admitted = coffee_stop_learning_pending_begin(
            &s_temperature_learning_outstanding);
        s_temperature_learning_pending = coffee_stop_learning_pending(
            s_temperature_learning_outstanding);
        s_temperature_learning_status.pending =
            s_temperature_learning_pending ? 1U : 0U;
        if (admitted) {
            s_temperature_learning_error[0] = '\0';
            s_temperature_learning_status.error[0] = '\0';
        }
        portEXIT_CRITICAL(&s_lock);
        if (!admitted) {
            set_job(queued.job_id, 3,
                    "temperature learning pending counter exhausted");
            portENTER_CRITICAL(&s_lock);
            coffee_text_copy(s_temperature_learning_error,
                sizeof(s_temperature_learning_error), "temperature learning pending counter exhausted");
            coffee_text_copy(s_temperature_learning_status.error,
                sizeof(s_temperature_learning_status.error), "temperature learning pending counter exhausted");
            portEXIT_CRITICAL(&s_lock);
            return queued.job_id;
        }
    }
    if (xQueueSend(s_shot_job_queue, &queued, 0) != pdTRUE) {
        if (queued.recipe.profile != nullptr)
            heap_caps_free(const_cast<coffee_profile_write_t *>(queued.recipe.profile));
        set_job(queued.job_id, 3, "shot storage job queue is full");
        if (stop_learning_request) {
            finish_stop_learning_request(nullptr, false,
                                         "shot storage job queue is full");
        }
        if (temperature_learning_request) {
            finish_temperature_learning_request(nullptr, false, false,
                "shot storage job queue is full");
        }
    }
    return queued.job_id;
}
