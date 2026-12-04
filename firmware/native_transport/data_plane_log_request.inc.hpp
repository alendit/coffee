

void complete_log_request(const LogRequest &request) {
    bool active_request = s_log_file != nullptr &&
        strcmp(s_active_name, request.name) == 0;
    if (s_log_file != nullptr) {
        if (!flush_log(active_request)) {
            set_job(request.job_id, 3,
                    active_request ? "log sync failed" : "log flush failed");
            return;
        }
        if (active_request) {
            refresh_catalog();
        }
    }
    char path[96];
    {
        coffee_text_t output_text = coffee_text_begin(path, sizeof(path));
        coffee_text_append(&output_text, kLogDirectory);
        coffee_text_append(&output_text, "/");
        coffee_text_append(&output_text, request.name);
    }
    FILE *file = fopen(path, "rb");
    if (file == nullptr) {
        set_job(request.job_id, 3, "log file unavailable");
        return;
    }
    struct stat info;
    if (stat(path, &info) != 0 || fseek(file, static_cast<long>(request.offset), SEEK_SET) != 0) {
        fclose(file);
        set_job(request.job_id, 3, "log range seek failed");
        return;
    }
    uint64_t file_size = static_cast<uint64_t>(info.st_size);
    uint64_t available = file_size > request.offset ?
        file_size - request.offset : 0;
    size_t read_capacity = request.length;
    if (available < read_capacity) {
        read_capacity = static_cast<size_t>(available);
    }
    uint8_t *payload = nullptr;
    if (read_capacity != 0) {
        payload = static_cast<uint8_t *>(heap_caps_malloc(
            read_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (payload == nullptr) {
            fclose(file);
            set_job(request.job_id, 3, "log result PSRAM unavailable");
            return;
        }
    }
    size_t length = read_capacity == 0 ? 0 : fread(payload, 1, read_capacity, file);
    bool read_error = ferror(file) != 0;
    fclose(file);
    if (read_error) {
        heap_caps_free(payload);
        set_job(request.job_id, 3, "log range read failed");
        return;
    }
    if (length == 0) {
        heap_caps_free(payload);
        payload = nullptr;
    }
    const uint32_t next_offset = request.offset + static_cast<uint32_t>(length);
    if (!complete_job_payload(request.job_id, payload, length, next_offset,
                              next_offset >= file_size) && payload != nullptr) {
        heap_caps_free(payload);
    }
}
