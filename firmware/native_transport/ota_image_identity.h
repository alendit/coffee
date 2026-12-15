#ifndef COFFEE_OTA_IMAGE_IDENTITY_H
#define COFFEE_OTA_IMAGE_IDENTITY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_OTA_RELEASE_MARKER "COFFEE_RELEASE_ID:"
#define COFFEE_OTA_RELEASE_MARKER_BYTES (sizeof(COFFEE_OTA_RELEASE_MARKER) - 1U)
#define COFFEE_OTA_RELEASE_ID_DIGITS 64U

typedef size_t (*coffee_ota_image_read_fn)(void *context,
                                           uint8_t *destination,
                                           size_t requested_bytes);

typedef struct {
    // Rust retains the 64 digits and a prefix length. No chunk is retained.
    uint8_t opaque[65];
} coffee_ota_release_scanner_t;

void coffee_ota_release_scanner_init(coffee_ota_release_scanner_t *scanner);
bool coffee_ota_release_scanner_update(coffee_ota_release_scanner_t *scanner,
                                       const uint8_t *bytes,
                                       size_t byte_count);
bool coffee_ota_release_scanner_finish(
    const coffee_ota_release_scanner_t *scanner,
    char release_id[COFFEE_OTA_RELEASE_ID_DIGITS + 1U]);

bool coffee_ota_find_release_id(coffee_ota_image_read_fn read_image,
                                void *context, uint32_t image_bytes,
                                char release_id[COFFEE_OTA_RELEASE_ID_DIGITS + 1U],
                                uint8_t *chunk, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
