#include "ota_image_identity.h"

bool coffee_ota_find_release_id(coffee_ota_image_read_fn read_image,
                                void *context, uint32_t image_bytes,
                                char release_id[COFFEE_OTA_RELEASE_ID_DIGITS + 1U],
                                uint8_t *chunk, size_t capacity) {
    if (read_image == NULL || release_id == NULL || chunk == NULL ||
        capacity == 0) return false;
    coffee_ota_release_scanner_t scanner;
    coffee_ota_release_scanner_init(&scanner);
    while (image_bytes != 0) {
        size_t want = image_bytes < capacity ? image_bytes : capacity;
        size_t count = read_image(context, chunk, want);
        if (count == 0 || count > want ||
            !coffee_ota_release_scanner_update(&scanner, chunk, count))
            return false;
        if (coffee_ota_release_scanner_finish(&scanner, release_id)) return true;
        image_bytes -= (uint32_t)count;
    }
    return false;
}
