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
    ESP_OK = 0,
};

typedef enum {
    ESP_OTA_IMG_UNDEFINED = 0,
    ESP_OTA_IMG_VALID = 1,
    ESP_OTA_IMG_PENDING_VERIFY = 2,
} esp_ota_img_states_t;

static const esp_partition_t kOta0 = {0x10000U, 0x990000U,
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

static bool reject_mark;
static unsigned marks, health_updates;
static int esp_ota_mark_app_valid_cancel_rollback() {
    assert(!s_lock && s_image_state == ESP_OTA_IMG_PENDING_VERIFY);
    const auto copy = current_slots();
    assert(copy.state == COFFEE_USB_OTA_POC_GOOD);
    assert(!strcmp(copy.slots[copy.good_slot].release_id, coffee_release_payload_id));
    assert(s_usb_ota_poc_diagnostics.main_health_us == 123456);
    ++marks;
    if (reject_mark) return -1;
    s_image_state = ESP_OTA_IMG_VALID;
    return ESP_OK;
}
static uint64_t coffee_usb_ota_poc_main_boot_elapsed_us() { return 123456; }
static bool coffee_usb_ota_poc_nvs_diagnostic_write(const char *key, uint64_t elapsed) {
    assert(!s_lock && !strcmp(key, "main_health_us") && elapsed == 123456);
    ++health_updates;
    return true;
}

static bool reject_selection;
static uint32_t selections, restarts, samples, reads;
static std::vector<uint8_t> main_image;

static int esp_partition_read(const esp_partition_t *image, uint32_t offset,
                              void *out, uint32_t length) {
    assert(!s_lock && image == &kOta0 && length <= 16384);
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

static void storage_sample_stack() {
    assert(!s_lock);
    ++samples;
}
