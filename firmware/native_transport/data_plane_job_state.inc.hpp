

void release_storage_mount() {
    if (s_sd_card == nullptr) {
        return;
    }
    sdmmc_card_t *card = s_sd_card;
    s_sd_card = nullptr;
    esp_vfs_fat_sdcard_unmount("/sd", card);
}

void set_job(uint32_t id, uint8_t state, const char *error = nullptr) {
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < kJobSlots; ++i) {
        if (s_jobs[i].id == id) {
            s_jobs[i].state = state;
            if (error != nullptr) {
                coffee_text_copy(s_jobs[i].error, sizeof(s_jobs[i].error), error);
            }
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

bool complete_job_payload(uint32_t id, uint8_t *payload, size_t length,
                          uint32_t next_offset, bool eof,
                          uint32_t storage_queue_us = 0,
                          uint32_t sqlite_us = 0,
                          uint32_t c_json_us = 0,
                          uint32_t payload_copy_us = 0) {
    if (length > COFFEE_SHOT_JOB_RESULT_MAX ||
        (length != 0 && payload == nullptr)) {
        return false;
    }
    uint8_t *retired = nullptr;
    bool found = false;
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < kJobSlots; ++i) {
        coffee_data_job_slot_t *job = &s_jobs[i];
        if (job->id != id) continue;
        retired = job->bytes;
        job->bytes = payload;
        job->length = static_cast<uint16_t>(length);
        job->next_offset = next_offset;
        job->eof = eof ? 1 : 0;
        job->storage_queue_us = storage_queue_us;
        job->sqlite_us = sqlite_us;
        job->c_json_us = c_json_us;
        job->payload_copy_us = payload_copy_us;
        job->state = 2;
        job->error[0] = '\0';
        found = true;
        break;
    }
    portEXIT_CRITICAL(&s_lock);
    if (retired != nullptr) heap_caps_free(retired);
    return found;
}

void complete_json_job(uint32_t id, const char *json, size_t length,
                       uint32_t next_offset = 0, bool eof = true,
                       uint32_t storage_queue_us = 0,
                       uint32_t sqlite_us = 0,
                       uint32_t c_json_us = 0,
                       size_t max_length = COFFEE_LOG_PAGE_MAX) {
    if (json == nullptr || length == 0 ||
        length > max_length || length > COFFEE_SHOT_JOB_RESULT_MAX) {
        set_job(id, 3, "shot query result exceeds its bound");
        return;
    }
    const uint64_t copy_started_us = now_us();
    uint8_t *payload = static_cast<uint8_t *>(heap_caps_malloc(
        length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (payload == nullptr) {
        set_job(id, 3, "shot query result PSRAM unavailable");
        return;
    }
    memcpy(payload, json, length);
    const uint32_t payload_copy_us = static_cast<uint32_t>(
        now_us() - copy_started_us);
    if (!complete_job_payload(id, payload, length, next_offset, eof,
                              storage_queue_us, sqlite_us, c_json_us,
                              payload_copy_us)) {
        heap_caps_free(payload);
    }
}

// Caller holds s_lock so job identity, slot ownership and payload are atomic.
coffee_data_job_slot_t *new_job_locked(uint8_t kind, uint8_t initial_state,
                                       uint8_t **retired_payload) {
    uint32_t id = s_next_job_id++;
    if (id == 0) {
        id = s_next_job_id++;
    }
    coffee_data_job_slot_t *job = &s_jobs[s_next_job_slot];
    *retired_payload = job->bytes;
    memset(job, 0, sizeof(*job));
    job->id = id;
    job->kind = kind;
    job->state = initial_state;
    s_next_job_slot = static_cast<uint8_t>((s_next_job_slot + 1U) % kJobSlots);
    return job;
}

uint32_t new_job(uint8_t kind, uint8_t initial_state) {
    uint8_t *retired_payload = nullptr;
    portENTER_CRITICAL(&s_lock);
    coffee_data_job_slot_t *job = new_job_locked(
        kind, initial_state, &retired_payload);
    const uint32_t id = job->id;
    portEXIT_CRITICAL(&s_lock);
    if (retired_payload != nullptr) heap_caps_free(retired_payload);
    return id;
}

void set_job_file(uint32_t id, const char *name) {
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < kJobSlots; ++i) {
        if (s_jobs[i].id == id) {
            coffee_text_copy(s_jobs[i].file_name, sizeof(s_jobs[i].file_name), name);
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}