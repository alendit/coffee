#include "ota_image_identity.h"

#include <stdlib.h>
#include <string.h>

#define COFFEE_OTA_SCAN_CHUNK_BYTES 2048U

static bool is_lower_hex(char value) {
    return (value >= '0' && value <= '9') ||
           (value >= 'a' && value <= 'f');
}

void coffee_ota_release_scanner_init(coffee_ota_release_scanner_t *scanner) {
    if (scanner != NULL) memset(scanner, 0, sizeof(*scanner));
}

static uint8_t joined_byte(const coffee_ota_release_scanner_t *scanner,
                           const uint8_t *bytes, size_t position) {
    if (position < scanner->tail_bytes) return scanner->tail[position];
    return bytes[position - scanner->tail_bytes];
}

bool coffee_ota_release_scanner_update(coffee_ota_release_scanner_t *scanner,
                                       const uint8_t *bytes,
                                       size_t byte_count) {
    if (scanner == NULL || (byte_count != 0 && bytes == NULL) ||
        byte_count > SIZE_MAX - scanner->tail_bytes) return false;
    if (scanner->found || byte_count == 0) return true;

    size_t combined_bytes = scanner->tail_bytes + byte_count;
    if (combined_bytes >= COFFEE_OTA_RELEASE_SCAN_PATTERN_BYTES) {
        size_t last_start = combined_bytes -
                            COFFEE_OTA_RELEASE_SCAN_PATTERN_BYTES;
        for (size_t start = 0; start <= last_start; ++start) {
            if (joined_byte(scanner, bytes, start) !=
                (uint8_t)COFFEE_OTA_RELEASE_MARKER[0]) continue;
            bool marker_matches = true;
            for (size_t i = 0; i < COFFEE_OTA_RELEASE_MARKER_BYTES; ++i) {
                if (joined_byte(scanner, bytes, start + i) !=
                    (uint8_t)COFFEE_OTA_RELEASE_MARKER[i]) {
                    marker_matches = false;
                    break;
                }
            }
            if (!marker_matches) continue;

            size_t identity_start = start + COFFEE_OTA_RELEASE_MARKER_BYTES;
            bool valid_identity = true;
            for (size_t i = 0; i < COFFEE_OTA_RELEASE_ID_DIGITS; ++i) {
                if (!is_lower_hex((char)joined_byte(scanner, bytes,
                                                    identity_start + i))) {
                    valid_identity = false;
                    break;
                }
            }
            if (!valid_identity) continue;
            for (size_t i = 0; i < COFFEE_OTA_RELEASE_ID_DIGITS; ++i) {
                scanner->release_id[i] = (char)joined_byte(
                    scanner, bytes, identity_start + i);
            }
            scanner->release_id[COFFEE_OTA_RELEASE_ID_DIGITS] = '\0';
            scanner->found = true;
            break;
        }
    }

    size_t retained = combined_bytes < COFFEE_OTA_RELEASE_SCAN_TAIL_BYTES ?
        combined_bytes : COFFEE_OTA_RELEASE_SCAN_TAIL_BYTES;
    size_t from_bytes = retained < byte_count ? retained : byte_count;
    size_t from_tail = retained - from_bytes;
    if (from_tail != 0) {
        memmove(scanner->tail,
                scanner->tail + scanner->tail_bytes - from_tail,
                from_tail);
    }
    if (from_bytes != 0) {
        memcpy(scanner->tail + from_tail, bytes + byte_count - from_bytes,
               from_bytes);
    }
    scanner->tail_bytes = retained;
    return true;
}

bool coffee_ota_release_scanner_finish(
    const coffee_ota_release_scanner_t *scanner,
    char release_id[COFFEE_OTA_RELEASE_ID_DIGITS + 1U]) {
    if (scanner == NULL || release_id == NULL || !scanner->found) return false;
    memcpy(release_id, scanner->release_id,
           COFFEE_OTA_RELEASE_ID_DIGITS + 1U);
    return true;
}

static bool release_scanner_has_id(
    const coffee_ota_release_scanner_t *scanner) {
    return scanner != NULL && scanner->found;
}

bool coffee_ota_find_release_id(coffee_ota_image_read_fn read_image,
                                void *context, uint32_t image_bytes,
                                char release_id[COFFEE_OTA_RELEASE_ID_DIGITS + 1U]) {
    if (read_image == NULL || release_id == NULL) return false;
    uint8_t *chunk = malloc(COFFEE_OTA_SCAN_CHUNK_BYTES);
    if (chunk == NULL) return false;
    coffee_ota_release_scanner_t scanner;
    coffee_ota_release_scanner_init(&scanner);
    uint32_t read_total = 0;
    bool ok = true;
    while (read_total < image_bytes && !release_scanner_has_id(&scanner)) {
        size_t want = image_bytes - read_total < COFFEE_OTA_SCAN_CHUNK_BYTES ?
            image_bytes - read_total : COFFEE_OTA_SCAN_CHUNK_BYTES;
        size_t count = read_image(context, chunk, want);
        if (count == 0 || count > want ||
            !coffee_ota_release_scanner_update(&scanner, chunk, count)) {
            ok = false;
            break;
        }
        read_total += (uint32_t)count;
    }
    free(chunk);
    return ok && coffee_ota_release_scanner_finish(&scanner, release_id);
}
