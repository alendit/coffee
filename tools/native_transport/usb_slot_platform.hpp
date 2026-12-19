// Hardware substitutions shared by the real update workers.
#pragma once

struct esp_partition_t {
    uint32_t address;
    size_t size;
    int subtype;
};

enum {
    ESP_PARTITION_TYPE_APP = 1,
    ESP_PARTITION_SUBTYPE_APP_OTA_0 = 10,
    ESP_PARTITION_SUBTYPE_APP_OTA_1 = 11,
    ESP_OK = 0, ESP_ERR_NOT_FOUND = 0x105, ESP_IMAGE_VERIFY_SILENT = 2,
};

typedef enum {
    ESP_OTA_IMG_UNDEFINED = 0,
    ESP_OTA_IMG_VALID = 1,
    ESP_OTA_IMG_PENDING_VERIFY = 2,
} esp_ota_img_states_t;

static const esp_partition_t kOta0 = {0x10000U, COFFEE_OTA_MAIN_SLOT_BYTES,
                                      ESP_PARTITION_SUBTYPE_APP_OTA_0};
static const esp_partition_t kOta1 = {0xaa0000U, 0x100000U,
                                      ESP_PARTITION_SUBTYPE_APP_OTA_1};
static const esp_partition_t *s_running = &kOta0;
static esp_ota_img_states_t s_image_state = ESP_OTA_IMG_VALID;
static const char *coffee_release_payload_id = kGoodRelease;

const esp_partition_t *esp_ota_get_running_partition(void) {
    return s_running;
}

const esp_partition_t *esp_partition_find_first(int type, int subtype,
                                                const char *label) {
    (void)label;
    if (type != ESP_PARTITION_TYPE_APP) return nullptr;
    if (subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return &kOta0;
    if (subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return &kOta1;
    return nullptr;
}

int esp_ota_get_state_partition(const esp_partition_t *partition,
                                esp_ota_img_states_t *state) {
    if (partition == nullptr || state == nullptr) return -1;
    *state = s_image_state;
    return ESP_OK;
}

static bool reject_mark, interrupt_copy, reject_write, observed_panic_context;
static unsigned journal_writes;
static unsigned marks, health_updates;
static int esp_ota_mark_app_valid_cancel_rollback() {
    assert(!s_lock && s_image_state == ESP_OTA_IMG_PENDING_VERIFY);
    if (coffee_update_slots(nullptr) == COFFEE_USB_OTA_POC_LOOKUP_PRESENT) {
        const auto copy = current_slots();
        assert(copy.state == COFFEE_USB_OTA_POC_GOOD);
        assert(!strcmp(copy.slots[copy.good_slot].release_id, coffee_release_payload_id));
        coffee_usb_ota_poc_diagnostics_t diag = {};
        assert(coffee_data_plane_usb_ota_poc_diagnostics(&diag));
        assert(diag.main_health_us == 123456 && diag.present_mask == 0x1f);
        assert(diag.recovery_profile.source_generation == 8 && diagnostic_reads == mounts);
    } else {
        assert(journal_writes);
    }
    ++marks;
    if (reject_mark) return -1;
    s_image_state = ESP_OTA_IMG_VALID;
    return ESP_OK;
}
static uint64_t coffee_usb_ota_poc_main_boot_elapsed_us() { return 123456; }
extern "C" bool commit_counter(const char *key, uint64_t elapsed) {
    assert(!s_lock && !strcmp(key, "main_health_us") && elapsed == 123456);
    ++health_updates;
    return true;
}

static bool reject_selection;
static uint32_t selections, restarts, samples, reads;
static std::vector<uint8_t> main_image;

static int esp_partition_read(const esp_partition_t *image, uint32_t offset,
                              void *out, uint32_t length) {
    assert(!s_lock && image == &kOta0 && length <= 65536);
    if (interrupt_copy) {
        s_last_uart_activity_us = now_us();
        interrupt_copy = false;
    }
    if (offset + length > main_image.size()) return -1;
    memcpy(out, main_image.data() + offset, length);
    ++reads;
    return ESP_OK;
}

static int esp_ota_set_boot_partition(const esp_partition_t *partition) {
    assert(!s_lock && partition == &kOta1);
    ++selections;
    return reject_selection ? -1 : ESP_OK;
}

static void esp_restart() {
    assert(!s_lock && selections && !reject_selection);
    ++restarts;
}

extern "C" void coffee_storage_transition(const char *) { assert(!s_lock); }
extern "C" void coffee_storage_warning(uint32_t) { abort(); }
extern "C" uint32_t coffee_storage_stack_free() {
    assert(!s_lock);
    ++samples;
    return 3456;
}

struct esp_partition_pos_t { uint32_t offset, size; };
struct esp_image_metadata_t { uint32_t image_len; };
static int esp_image_verify(int mode, const esp_partition_pos_t *position,
                            esp_image_metadata_t *metadata) {
    assert(!s_lock && mode == ESP_IMAGE_VERIFY_SILENT && position->offset == kOta0.address);
    assert(observed_panic_context && position->size == COFFEE_OTA_MAIN_SLOT_BYTES);
    metadata->image_len = main_image.size();
    return ESP_OK;
}
struct InternalHeapSample { uint32_t free_bytes, largest_block; };
static InternalHeapSample internal_heap_sample() { return {40000, 30000}; }
static void coffee_panic_record_set_candidate(const char *tx, const char *release) {
    assert(!s_lock && !strcmp(tx, kGoodSha) && !strcmp(release, kCandidateRelease));
    observed_panic_context = true;
}
static FILE *s_log_file;
static bool log_paused;
static void flush_log() { assert(!s_lock); log_paused = true; }
static void open_current_log() { assert(!s_lock); log_paused = false; }

extern "C" const char *coffee_host_journal_path(const char *path, bool write) {
    assert(!s_lock);
    if (path[0] != '/') return path;
    const char *local = local_path(path);
    if (write) {
        if (reject_write) { errno = EIO; return nullptr; }
        ++journal_writes;
    } else {
        ++journal_reads;
    }
    return local;
}

extern "C" void coffee_stage_log(bool open) {
    if (open) open_current_log();
    else if (s_log_file != nullptr) {
        flush_log();
        fclose(s_log_file);
        s_log_file = nullptr;
    }
}
