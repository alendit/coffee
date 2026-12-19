extern "C" bool coffee_data_plane_job(uint32_t job_id, coffee_data_job_t *job) {
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_job_read(job_id, job);
    portEXIT_CRITICAL(&s_lock);
    return found;
}

extern "C" bool coffee_data_plane_job_payload(
    uint32_t job_id, uint32_t offset, uint8_t *bytes, uint16_t capacity,
    uint16_t *length, uint16_t *total_length) {
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_job_page(job_id, offset, bytes, capacity, length, total_length);
    portEXIT_CRITICAL(&s_lock);
    return found;
}
