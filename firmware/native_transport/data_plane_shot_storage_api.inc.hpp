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
    uint8_t job_kind = kJobRecipe;
    switch (request->kind) {
        case COFFEE_SHOT_REQUEST_RECIPE_CREATE:
        case COFFEE_SHOT_REQUEST_RECIPE_REVISE:
        case COFFEE_SHOT_REQUEST_RECIPE_ARCHIVE:
        case COFFEE_SHOT_REQUEST_RECIPE_SELECT:
        case COFFEE_SHOT_REQUEST_RECIPE_DETAIL:
            if (request->kind != COFFEE_SHOT_REQUEST_RECIPE_CREATE &&
                request->kind != COFFEE_SHOT_REQUEST_RECIPE_REVISE &&
                request->id[0] == '\0') return 0;
            break;
        case COFFEE_SHOT_REQUEST_RECIPE_PAGE:
            if (request->limit == 0 ||
                request->limit > COFFEE_RECIPE_PAGE_MAX ||
                request->offset > 100000) return 0;
            break;
        case COFFEE_SHOT_REQUEST_SHOT_PAGE:
            job_kind = kJobShot;
            if (request->limit == 0 || request->limit > COFFEE_SHOT_PAGE_MAX ||
                request->offset > 100000) return 0;
            break;
        case COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE:
            job_kind = kJobShot;
            if (request->payload.statistics_page.from_utc_us < 0 ||
                request->payload.statistics_page.to_utc_us <=
                    request->payload.statistics_page.from_utc_us ||
                request->limit == 0 ||
                request->limit > COFFEE_SHOT_STATISTICS_PAGE_MAX ||
                request->payload.statistics_page.snapshot_rowid < 0 ||
                (!request->payload.statistics_page.has_snapshot &&
                    request->payload.statistics_page.snapshot_rowid != 0) ||
                (request->payload.statistics_page.has_cursor &&
                    (!request->payload.statistics_page.has_snapshot ||
                     request->payload.statistics_page.cursor_start_utc_us <
                        request->payload.statistics_page.from_utc_us ||
                     request->payload.statistics_page.cursor_start_utc_us >=
                        request->payload.statistics_page.to_utc_us ||
                     request->id[0] == '\0')) ||
                (!request->payload.statistics_page.has_cursor &&
                    request->id[0] != '\0'))
                return 0;
            break;
        case COFFEE_SHOT_REQUEST_SHOT_DETAIL:
        case COFFEE_SHOT_REQUEST_REVIEW_GET:
        case COFFEE_SHOT_REQUEST_REVIEW_SAVE:
            job_kind = kJobShot;
            if (request->id[0] == '\0') return 0;
            break;
        case COFFEE_SHOT_REQUEST_SHOT_SAMPLES:
            job_kind = kJobShot;
            if (request->id[0] == '\0' || request->limit == 0 ||
                request->limit > COFFEE_SHOT_SAMPLE_PAGE_MAX ||
                request->offset > 100000) return 0;
            break;
        case COFFEE_SHOT_REQUEST_SHOT_SCALE_EVENTS:
            job_kind = kJobShot;
            if (request->id[0] == '\0' || request->limit == 0 ||
                request->limit > COFFEE_SHOT_SCALE_EVENT_PAGE_MAX ||
                request->offset > 100000) return 0;
            break;
        case COFFEE_SHOT_REQUEST_SHOT_PRESSURE_EVENTS:
            job_kind = kJobShot;
            if (request->id[0] == '\0' || request->limit == 0 ||
                request->limit > COFFEE_SHOT_PRESSURE_EVENT_PAGE_MAX ||
                request->offset > 100000) return 0;
            break;
        case COFFEE_SHOT_REQUEST_RECORDING_SAMPLES:
        case COFFEE_SHOT_REQUEST_RECORDING_SCALE_EVENTS:
        case COFFEE_SHOT_REQUEST_RECORDING_PRESSURE_EVENTS:
            job_kind = kJobShot;
            if (request->id[0] == '\0' || request->limit == 0 ||
                request->recording_columns > 2 ||
                request->limit > (request->recording_columns ?
                    COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX :
                    COFFEE_SHOT_RECORDING_PAGE_MAX) ||
                request->offset > 100000) return 0;
            break;
        case COFFEE_SHOT_REQUEST_FLOW_DEBUG_PAGE:
            job_kind = kJobShot;
            if (request->id[0] == '\0' || request->limit == 0 ||
                request->limit > 4U || request->offset > 100000)
                return 0;
            break;
        case COFFEE_SHOT_REQUEST_STOP_LEARNING_UPDATE: {
            job_kind = kJobShot;
            const coffee_stop_learning_update_t &update =
                request->stop_learning;
            const size_t profile_length = strnlen(update.profile_key,
                sizeof(update.profile_key));
            const size_t shot_length = strnlen(update.shot_id,
                sizeof(update.shot_id));
            if (profile_length == 0 || profile_length >=
                    sizeof(update.profile_key) || shot_length == 0 ||
                shot_length >= sizeof(update.shot_id) ||
                update.target_cg <= 0 || update.final_yield_cg < 0) return 0;
            break;
        }
        case COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET: {
            job_kind = kJobShot;
            const size_t profile_length = strnlen(
                request->stop_learning.profile_key,
                sizeof(request->stop_learning.profile_key));
            if (profile_length >= sizeof(request->stop_learning.profile_key))
                return 0;
            break;
        }
        case COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET: {
            job_kind = kJobShot;
            const size_t profile_length = strnlen(
                request->payload.temperature_learning_profile_key,
                sizeof(request->payload.temperature_learning_profile_key));
            if (profile_length >=
                    sizeof(request->payload.temperature_learning_profile_key))
                return 0;
            break;
        }
        default:
            return 0;
    }
    coffee_shot_request_t queued = *request;
    queued.job_id = new_job(job_kind, 1);
    queued.submitted_at_us = now_us();
    const bool stop_learning_request =
        request->kind == COFFEE_SHOT_REQUEST_STOP_LEARNING_UPDATE ||
        request->kind == COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET;
    const bool temperature_learning_request =
        request->kind == COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET;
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
