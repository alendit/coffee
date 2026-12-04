// Links the production main-slot admission helper against a fake SDK surface.
#include "usb_ota_poc.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>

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
extern "C" const char coffee_release_payload_id[] =
    "2222222222222222222222222222222222222222222222222222222222222222";
static char s_runtime_id[] = "0200000000a1-11290";
static int s_lock;

#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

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

// COFFEE_PRODUCTION_MAIN_IDENTITY

int main() {
    (void)s_lock;
    const esp_partition_t *running = nullptr;
    assert(coffee_usb_ota_poc_runtime_release_matches(
        coffee_release_payload_id, coffee_release_payload_id));
    assert(!coffee_usb_ota_poc_runtime_release_matches(
        s_runtime_id, coffee_release_payload_id));
    assert(usb_ota_poc_partition_is_confirmed_main(
        coffee_release_payload_id, &running));
    assert(running == &kOta0);
    assert(!usb_ota_poc_partition_is_confirmed_main(
        "3333333333333333333333333333333333333333333333333333333333333333",
        nullptr));
    s_image_state = ESP_OTA_IMG_PENDING_VERIFY;
    assert(!usb_ota_poc_partition_is_confirmed_main(
        coffee_release_payload_id, nullptr));
    s_running = &kOta1;
    s_image_state = ESP_OTA_IMG_VALID;
    assert(!usb_ota_poc_partition_is_confirmed_main(
        coffee_release_payload_id, nullptr));
    std::puts("main identity admission uses embedded release and SDK state");
    return 0;
}
