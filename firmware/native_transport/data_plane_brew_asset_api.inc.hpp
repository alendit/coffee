namespace {

bool brew_asset_take();

bool brew_asset_take() {
    if (s_brew_asset_mutex == nullptr) {
        SemaphoreHandle_t created = xSemaphoreCreateMutex();
        if (created == nullptr) return false;
        bool keep_created = false;
        portENTER_CRITICAL(&s_lock);
        if (s_brew_asset_mutex == nullptr) {
            s_brew_asset_mutex = created;
            keep_created = true;
        }
        portEXIT_CRITICAL(&s_lock);
        if (!keep_created) vSemaphoreDelete(created);
    }
    return xSemaphoreTake(s_brew_asset_mutex, portMAX_DELAY) == pdTRUE;
}

bool brew_path_exists(const char *path) {
    struct stat info = {};
    return stat(path, &info) == 0;
}

bool brew_tx_exists(void *context, const char *path) {
    (void)context;
    return brew_path_exists(path);
}

int brew_tx_rename(void *context, const char *from, const char *to) {
    (void)context;
    return rename(from, to);
}

int brew_tx_remove(void *context, const char *path) {
    (void)context;
    return remove(path);
}

coffee_brew_asset_fs_t brew_asset_fs() {
    coffee_brew_asset_fs_t fs = {nullptr, brew_tx_exists,
                                 brew_tx_rename, brew_tx_remove};
    return fs;
}

bool brew_digest_text_valid(const char *sha256) {
    if (sha256 == nullptr || strlen(sha256) != 64) return false;
    for (size_t i = 0; i < 64; ++i) {
        if (!((sha256[i] >= '0' && sha256[i] <= '9') ||
              (sha256[i] >= 'a' && sha256[i] <= 'f'))) return false;
    }
    return true;
}

bool brew_asset_elf_valid(const char *path, uint32_t size_bytes) {
    if (size_bytes < 52 || size_bytes > kBrewAlgorithmMaxBytes) return false;
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    uint8_t *bytes = static_cast<uint8_t *>(heap_caps_malloc(
        size_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    bool read_ok = bytes != nullptr &&
        fread(bytes, 1, size_bytes, file) == size_bytes;
    if (fclose(file) != 0) read_ok = false;
    if (!read_ok) {
        if (bytes != nullptr) heap_caps_free(bytes);
        return false;
    }
    char reason[64];
    bool valid = coffee_brew_elf_validate(bytes, size_bytes, 94U, true,
                                           reason, sizeof(reason));
    heap_caps_free(bytes);
    return valid;
}

int brew_asset_recover_locked() {
    if (!__atomic_load_n(&s_storage_probe_completed, __ATOMIC_ACQUIRE)) return -2;
    struct stat root = {};
    if (stat("/sd", &root) != 0) return errno == ENOENT || errno == ENODEV ? 0 : -1;
    if (!S_ISDIR(root.st_mode)) return -1;
    struct stat dir = {};
    if (stat(kBrewDirectory, &dir) != 0) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(dir.st_mode)) return -1;
    bool current = false;
    coffee_brew_asset_fs_t fs = brew_asset_fs();
    if (!coffee_brew_asset_recover(&fs, kBrewAlgorithmPath,
            kBrewAlgorithmBackupPath, kBrewAlgorithmTempPath, &current))
        return -1;
    return current ? 1 : 0;
}

}  // namespace

extern "C" int coffee_data_plane_brew_asset_prepare(void) {
    if (!brew_asset_take()) return -1;
    int result = s_brew_asset_active || usb_ota_poc_storage_is_reserved() ?
        -3 : brew_asset_recover_locked();
    xSemaphoreGive(s_brew_asset_mutex);
    return result;
}

extern "C" bool coffee_data_plane_brew_asset_begin(
    uint32_t token, uint32_t size_bytes, const char *sha256) {
    if (token == 0 || size_bytes == 0 || size_bytes > kBrewAlgorithmMaxBytes ||
        !brew_digest_text_valid(sha256) || !brew_asset_take()) return false;
    bool result = false;
    bool reserved_writer = !usb_ota_poc_storage_is_reserved() &&
        coffee_brew_asset_writer_begin(&s_brew_asset_active);
    if (reserved_writer) {
        if (s_sd_card != nullptr && brew_asset_recover_locked() >= 0) {
            if ((mkdir(COFFEE_NATIVE_MODULE_SD_ROOT, 0775) != 0 && errno != EEXIST) ||
                    (mkdir(kBrewDirectory, 0775) != 0 && errno != EEXIST)) {
                coffee_brew_asset_writer_end(&s_brew_asset_active);
                xSemaphoreGive(s_brew_asset_mutex);
                return false;
            }
            s_brew_asset_file = fopen(kBrewAlgorithmTempPath, "wb");
            if (s_brew_asset_file != nullptr) {
                s_brew_asset_token = token;
                s_brew_asset_size = size_bytes;
                s_brew_asset_received = 0;
                coffee_text_copy(s_brew_asset_sha256, sizeof(s_brew_asset_sha256),
                    sha256);
                result = true;
            }
        }
        if (!result) coffee_brew_asset_writer_end(&s_brew_asset_active);
    }
    xSemaphoreGive(s_brew_asset_mutex);
    return result;
}

extern "C" bool coffee_data_plane_brew_asset_write(
    uint32_t token, uint32_t offset, const uint8_t *bytes, size_t length) {
    if (token == 0 || bytes == nullptr || length == 0 ||
        length > COFFEE_NETWORK_BLOCK_BYTES || !brew_asset_take()) return false;
    bool result = false;
    if (s_brew_asset_active && token == s_brew_asset_token &&
        s_brew_asset_file != nullptr && offset == s_brew_asset_received &&
        offset <= s_brew_asset_size && length <= s_brew_asset_size - offset &&
        fwrite(bytes, 1, length, s_brew_asset_file) == length) {
        s_brew_asset_received += static_cast<uint32_t>(length);
        result = true;
    }
    xSemaphoreGive(s_brew_asset_mutex);
    return result;
}

extern "C" bool coffee_data_plane_brew_asset_commit(uint32_t token) {
    if (token == 0 || !brew_asset_take()) return false;
    bool result = false;
    if (!s_brew_asset_active || token != s_brew_asset_token ||
        s_brew_asset_file == nullptr || s_brew_asset_received != s_brew_asset_size) {
        xSemaphoreGive(s_brew_asset_mutex);
        return false;
    }
    bool synced = fflush(s_brew_asset_file) == 0 &&
        fsync(fileno(s_brew_asset_file)) == 0;
    if (fclose(s_brew_asset_file) != 0) synced = false;
    s_brew_asset_file = nullptr;
    char actual_sha256[65] = {};
    if (synced && hash_file(kBrewAlgorithmTempPath, s_brew_asset_size,
                            actual_sha256) &&
        strcmp(actual_sha256, s_brew_asset_sha256) == 0 &&
        brew_asset_elf_valid(kBrewAlgorithmTempPath, s_brew_asset_size)) {
        coffee_brew_asset_fs_t fs = brew_asset_fs();
        result = coffee_brew_asset_install(&fs, kBrewAlgorithmPath,
            kBrewAlgorithmBackupPath, kBrewAlgorithmTempPath);
    }
    if (result) {
        coffee_brew_asset_writer_end(&s_brew_asset_active);
        s_brew_asset_token = 0;
        s_brew_asset_size = 0;
        s_brew_asset_received = 0;
        s_brew_asset_sha256[0] = '\0';
    }
    xSemaphoreGive(s_brew_asset_mutex);
    return result;
}

extern "C" void coffee_data_plane_brew_asset_abort(uint32_t token) {
    if (token == 0 || !brew_asset_take()) return;
    if (s_brew_asset_active && token == s_brew_asset_token) {
        if (s_brew_asset_file != nullptr) fclose(s_brew_asset_file);
        s_brew_asset_file = nullptr;
        (void)remove(kBrewAlgorithmTempPath);
        coffee_brew_asset_writer_end(&s_brew_asset_active);
        s_brew_asset_token = 0;
        s_brew_asset_size = 0;
        s_brew_asset_received = 0;
        s_brew_asset_sha256[0] = '\0';
    }
    xSemaphoreGive(s_brew_asset_mutex);
}

extern "C" int coffee_data_plane_brew_asset_writer_state(uint32_t token) {
    if (token == 0 || !brew_asset_take()) return -1;
    int result = !s_brew_asset_active ? 0 :
        s_brew_asset_token == token ? 1 : 2;
    xSemaphoreGive(s_brew_asset_mutex);
    return result;
}
