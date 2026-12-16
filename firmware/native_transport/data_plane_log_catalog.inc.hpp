

bool is_resource_log_name(const char *name) {
    return name != nullptr &&
        (strcmp(name, COFFEE_RESOURCE_LOG_CURRENT_NAME) == 0 ||
         strcmp(name, COFFEE_RESOURCE_LOG_PREVIOUS_NAME) == 0);
}

bool is_capture_log_name(const char *name) {
    if (name == nullptr || strncmp(name, "capture-", 8) != 0) {
        return false;
    }
    size_t length = strnlen(name, COFFEE_LOG_NAME_BYTES);
    if (length < 17 || length >= COFFEE_LOG_NAME_BYTES ||
        strcmp(name + length - 6, ".jsonl") != 0) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        char value = name[i];
        if (!((value >= 'a' && value <= 'z') ||
              (value >= '0' && value <= '9') || value == '-' || value == '.')) {
            if (value == 'T' || value == 'Z') {
                continue;
            }
            return false;
        }
    }
    return true;
}

bool safe_log_name(const char *name) {
    return is_resource_log_name(name) || is_capture_log_name(name);
}

bool is_capture_log_file(const char *name) {
    return is_capture_log_name(name);
}

bool catalog_contains(const char *name) {
    bool found = false;
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < s_file_count; ++i) {
        if (strcmp(s_files[i].name, name) == 0) {
            found = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return found;
}

bool mount_storage() {
    if (s_sd_card != nullptr) {
        if (mkdir(kLogDirectory, 0775) != 0 && errno != EEXIST) {
            status_error("cannot create capture log directory");
        }
        return true;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.max_freq_khz = 10000;
    spi_bus_config_t bus = {};
    bus.miso_io_num = 35;
    bus.mosi_io_num = 37;
    bus.sclk_io_num = 36;
    bus.quadwp_io_num = GPIO_NUM_NC;
    bus.quadhd_io_num = GPIO_NUM_NC;
    bus.max_transfer_sz = 4000;
    bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_SCLK |
                SPICOMMON_BUSFLAG_MISO | SPICOMMON_BUSFLAG_MOSI;
    auto host_id = static_cast<spi_host_device_t>(host.slot);
    esp_err_t result = spi_bus_initialize(host_id, &bus, SPI_DMA_CH_AUTO);
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
        status_error(esp_err_to_name(result));
        return false;
    }

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = host_id;
    slot.gpio_cs = GPIO_NUM_4;
    esp_vfs_fat_mount_config_t mount = {};
    mount.format_if_mount_failed = false;
    mount.max_files = 8;
    mount.allocation_unit_size = 16 * 1024;
    result = esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mount, &s_sd_card);
    if (result != ESP_OK) {
        storage_stage_error("mount", result, 0, ESP_OK);
        return false;
    }
    uint64_t total_bytes = 0;
    uint64_t free_bytes = 0;
    result = esp_vfs_fat_info("/sd", &total_bytes, &free_bytes);
    if (result != ESP_OK) {
        int saved_errno = errno;
        esp_err_t card_status = sdmmc_get_status(s_sd_card);
        storage_stage_error("info", result, saved_errno, card_status);
        release_storage_mount();
        return false;
    }
    const bool log_directory_ready =
        mkdir(kLogDirectory, 0775) == 0 || errno == EEXIST;
    portENTER_CRITICAL(&s_lock);
    s_storage_state = 1;
    s_storage_error[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    if (!log_directory_ready)
        status_error("cannot create capture log directory");
    return true;
}

bool is_log_file(const char *name) {
    return safe_log_name(name);
}

bool copy_log_name(char *destination, size_t capacity, const char *source) {
    size_t length = strnlen(source, capacity);
    if (length == 0 || length >= capacity) {
        return false;
    }
    memcpy(destination, source, length + 1U);
    return true;
}

bool make_log_path(char *path, size_t capacity, const char *name) {
    const size_t directory_length = sizeof(kLogDirectory) - 1U;
    size_t name_length = strnlen(name, COFFEE_LOG_NAME_BYTES);
    if (name_length == 0 || name_length >= COFFEE_LOG_NAME_BYTES ||
        directory_length + 1U + name_length + 1U > capacity) {
        return false;
    }
    memcpy(path, kLogDirectory, directory_length);
    path[directory_length] = '/';
    memcpy(path + directory_length + 1U, name, name_length + 1U);
    return true;
}

void refresh_catalog() {
    DIR *directory = opendir(kLogDirectory);
    if (directory == nullptr) {
        return;
    }
    coffee_log_file_t local[COFFEE_LOG_MAX_FILES] = {};
    size_t count = 0;
    uint64_t capture_total = 0;
    uint64_t resource_total = 0;
    uint32_t capture_count = 0;
    uint32_t resource_count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != nullptr) {
        if (!is_log_file(entry->d_name)) {
            continue;
        }
        char path[96];
        if (!make_log_path(path, sizeof(path), entry->d_name)) {
            continue;
        }
        struct stat info;
        if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
            continue;
        }
        if (is_capture_log_file(entry->d_name)) {
            capture_total += static_cast<uint64_t>(info.st_size);
            ++capture_count;
        } else {
            resource_total += static_cast<uint64_t>(info.st_size);
            ++resource_count;
        }
        if (count < COFFEE_LOG_MAX_FILES) {
            if (!copy_log_name(local[count].name, sizeof(local[count].name),
                               entry->d_name)) {
                continue;
            }
            local[count].size_bytes = static_cast<uint64_t>(info.st_size);
            ++count;
        } else {
            size_t oldest = 0;
            for (size_t i = 1; i < count; ++i) {
                if (strcmp(local[i].name, local[oldest].name) < 0) {
                    oldest = i;
                }
            }
            if (strcmp(entry->d_name, local[oldest].name) > 0) {
                if (!copy_log_name(local[oldest].name,
                                   sizeof(local[oldest].name), entry->d_name)) {
                    continue;
                }
                local[oldest].size_bytes = static_cast<uint64_t>(info.st_size);
            }
        }
    }
    closedir(directory);
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = i + 1; j < count; ++j) {
            if (strcmp(local[j].name, local[i].name) < 0) {
                coffee_log_file_t temporary = local[i];
                local[i] = local[j];
                local[j] = temporary;
            }
        }
    }
    portENTER_CRITICAL(&s_lock);
    memcpy(s_files, local, sizeof(local));
    s_file_count = count;
    s_total_log_bytes = capture_total;
    s_capture_file_count = capture_count;
    s_status.log_total_bytes = capture_total;
    s_status.log_files = capture_count;
    s_status.log_pruned_files = s_pruned_files;
    s_status.resource_history_files = resource_count;
    s_status.resource_history_total_bytes = resource_total;
    portEXIT_CRITICAL(&s_lock);
}

bool remove_oldest_log_file() {
    DIR *directory = opendir(kLogDirectory);
    if (directory == nullptr) {
        return false;
    }
    char oldest[COFFEE_LOG_NAME_BYTES] = {};
    struct dirent *entry;
    while ((entry = readdir(directory)) != nullptr) {
        if (is_capture_log_file(entry->d_name) &&
            strnlen(entry->d_name, sizeof(oldest)) < sizeof(oldest) &&
            (oldest[0] == '\0' || strcmp(entry->d_name, oldest) < 0)) {
            copy_log_name(oldest, sizeof(oldest), entry->d_name);
        }
    }
    closedir(directory);
    if (oldest[0] == '\0') {
        return false;
    }
    char path[96];
    if (!make_log_path(path, sizeof(path), oldest)) {
        return false;
    }
    struct stat info;
    uint64_t size = stat(path, &info) == 0 ? static_cast<uint64_t>(info.st_size) : 0;
    if (remove(path) != 0) {
        return false;
    }
    if (s_total_log_bytes >= size) {
        s_total_log_bytes -= size;
    } else {
        s_total_log_bytes = 0;
    }
    ++s_pruned_files;
    portENTER_CRITICAL(&s_lock);
    if (s_capture_file_count != 0) --s_capture_file_count;
    s_status.log_total_bytes = s_total_log_bytes;
    s_status.log_files = s_capture_file_count;
    s_status.log_pruned_files = s_pruned_files;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

bool flush_log(bool durable = false) {
    if (s_log_file == nullptr) {
        return true;
    }
    uint64_t started = now_us();
    bool okay = durable ? sync_file(s_log_file) : fflush(s_log_file) == 0;
    uint64_t elapsed = now_us() - started;
    portENTER_CRITICAL(&s_lock);
    s_status.last_flush_us = elapsed;
    if (elapsed > s_status.max_flush_us) {
        s_status.max_flush_us = elapsed;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!okay) {
        status_error(durable ? "SD sync failed" : "SD flush failed");
    }
    s_last_flush_at_us = now_us();
    return okay;
}

bool open_new_log() {
    time_t epoch = time(nullptr);
    struct tm utc = {};
    char stamp[32] = {};
    bool has_wall_clock = epoch >= 1704067200 &&
        gmtime_r(&epoch, &utc) != nullptr &&
        utc.tm_year >= 124 && utc.tm_year <= 8099 &&
        coffee_capture_stamp(&stamp, utc.tm_year + 1900,
            (utc.tm_mon + 1) * 100 + utc.tm_mday,
            utc.tm_hour * 10000 + utc.tm_min * 100 + utc.tm_sec);
    if (!has_wall_clock) {
        {
            coffee_text_t output_text = coffee_text_begin(stamp, sizeof(stamp));
            coffee_text_unsigned(&output_text, static_cast<unsigned long long>(now_us()), 10, 20, 0);
        }
    }
    for (unsigned suffix = 0; suffix < 1000; ++suffix) {
        char name[64];
        if (suffix == 0) {
            {
                coffee_text_t output_text = coffee_text_begin(name, sizeof(name));
                coffee_text_append(&output_text, "capture-");
                coffee_text_append(&output_text, stamp);
                coffee_text_append(&output_text, ".jsonl");
            }
        } else {
            {
                coffee_text_t output_text = coffee_text_begin(name, sizeof(name));
                coffee_text_append(&output_text, "capture-");
                coffee_text_append(&output_text, stamp);
                coffee_text_append(&output_text, "-");
                coffee_text_unsigned(&output_text, suffix, 10, 3, 0);
                coffee_text_append(&output_text, ".jsonl");
            }
        }
        char path[96];
        if (!make_log_path(path, sizeof(path), name)) {
            status_error("capture filename is too long");
            return false;
        }
        if (access(path, F_OK) == 0) {
            continue;
        }
        s_log_file = fopen(path, "ab");
        if (s_log_file == nullptr) {
            status_error("cannot open capture log");
            return false;
        }
        copy_log_name(s_active_name, sizeof(s_active_name), name);
        s_active_file_bytes = 0;
        portENTER_CRITICAL(&s_lock);
        copy_log_name(s_status.active_path, sizeof(s_status.active_path), name);
        ++s_capture_file_count;
        s_status.log_files = s_capture_file_count;
        portEXIT_CRITICAL(&s_lock);
        return true;
    }
    status_error("capture filename space exhausted");
    return false;
}

bool open_current_log() {
    DIR *directory = opendir(kLogDirectory);
    if (directory == nullptr) {
        return false;
    }
    char newest[COFFEE_LOG_NAME_BYTES] = {};
    struct dirent *entry;
    while ((entry = readdir(directory)) != nullptr) {
        if (is_capture_log_file(entry->d_name) &&
            strnlen(entry->d_name, sizeof(newest)) < sizeof(newest) &&
            (newest[0] == '\0' || strcmp(entry->d_name, newest) > 0)) {
            copy_log_name(newest, sizeof(newest), entry->d_name);
        }
    }
    closedir(directory);
    if (newest[0] != '\0') {
        char path[96];
        if (!make_log_path(path, sizeof(path), newest)) {
            return false;
        }
        struct stat info;
        if (stat(path, &info) == 0 && static_cast<uint64_t>(info.st_size) < kMaxFileBytes) {
            s_log_file = fopen(path, "ab");
            if (s_log_file != nullptr) {
                copy_log_name(s_active_name, sizeof(s_active_name), newest);
                s_active_file_bytes = static_cast<uint64_t>(info.st_size);
                portENTER_CRITICAL(&s_lock);
                copy_log_name(s_status.active_path, sizeof(s_status.active_path), newest);
                portEXIT_CRITICAL(&s_lock);
                return true;
            }
        }
    }
    return open_new_log();
}

bool ensure_log_space(size_t incoming) {
    if (incoming > kMaxFileBytes || incoming > kMaxLogBytes) {
        return false;
    }
    if (s_log_file != nullptr && s_active_file_bytes + incoming > kMaxFileBytes) {
        flush_log();
        fclose(s_log_file);
        s_log_file = nullptr;
    }
    while (s_total_log_bytes + incoming > kMaxLogBytes) {
        if (s_log_file != nullptr) {
            flush_log();
            fclose(s_log_file);
            s_log_file = nullptr;
        }
        if (!remove_oldest_log_file()) {
            return false;
        }
    }
    if (s_log_file == nullptr && !open_new_log()) {
        return false;
    }
    return true;
}

size_t encode_record(const coffee_capture_record_t &record, char *line, size_t capacity) {
    char runtime_id[sizeof(s_runtime_id)];
    char profile_revision[sizeof(s_profile_revision)];
    char firmware_revision[sizeof(s_firmware_revision)];
    char transport_revision[sizeof(s_transport_revision)];
    portENTER_CRITICAL(&s_lock);
    memcpy(runtime_id, s_runtime_id, sizeof(runtime_id));
    memcpy(profile_revision, s_profile_revision, sizeof(profile_revision));
    memcpy(firmware_revision, s_firmware_revision, sizeof(firmware_revision));
    memcpy(transport_revision, s_transport_revision, sizeof(transport_revision));
    portEXIT_CRITICAL(&s_lock);
    return coffee_capture_record_jsonl(&record, runtime_id, profile_revision,
                                       firmware_revision, transport_revision,
                                       line, capacity);
}

void write_record(const coffee_capture_record_t &record, StorageFiles &files) {
    char *line = reinterpret_cast<char *>(files.bytes);
    size_t length = encode_record(record, line, kCaptureJsonLineBufferBytes);
    if (length == 0 || !ensure_log_space(length)) {
        status_error("capture log limit or encoder error");
        return;
    }
    uint64_t started = now_us();
    size_t written = fwrite(line, 1, length, s_log_file);
    int write_errno = 0;
    bool stream_error = false;
    if (written != length) {
        write_errno = errno;
        stream_error = ferror(s_log_file) != 0;
    }
    uint64_t elapsed = now_us() - started;
    if (written != length) {
        record_first_capture_failure(write_errno, stream_error, written,
                                     length, elapsed);
        status_error("capture log write failed");
        return;
    }
    s_active_file_bytes += written;
    s_total_log_bytes += written;
    portENTER_CRITICAL(&s_lock);
    s_status.last_write_us = elapsed;
    if (elapsed > s_status.max_write_us) {
        s_status.max_write_us = elapsed;
    }
    s_status.log_total_bytes = s_total_log_bytes;
    s_status.log_files = s_capture_file_count;
    portEXIT_CRITICAL(&s_lock);
    uint64_t after = now_us();
    if (after - s_last_catalog_at_us >= 1000000) {
        refresh_catalog();
        s_last_catalog_at_us = after;
    }
}