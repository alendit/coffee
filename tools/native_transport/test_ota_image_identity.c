#include "ota_image_identity.h"

#include <stdio.h>
#include <string.h>

#define SCAN_CHUNK_BYTES 2048U
#define TEST_IMAGE_BYTES (SCAN_CHUNK_BYTES * 2U + 37U)
#define RELEASE_MARKER "COFFEE_RELEASE_ID:"
#define RELEASE_ID "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

typedef struct {
    const uint8_t *bytes;
    size_t length;
    size_t offset;
    size_t calls;
    size_t maximum_request;
} fake_image_t;

static uint8_t scratch[SCAN_CHUNK_BYTES];

static size_t fake_read(void *context, uint8_t *destination,
                        size_t requested_bytes) {
    fake_image_t *image = context;
    image->calls++;
    if (requested_bytes > image->maximum_request) {
        image->maximum_request = requested_bytes;
    }
    size_t remaining = image->length - image->offset;
    size_t count = requested_bytes < remaining ? requested_bytes : remaining;
    memcpy(destination, image->bytes + image->offset, count);
    image->offset += count;
    return count;
}

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #expression); \
        return false; \
    } \
} while (0)

static bool test_marker_crossing_chunk_boundary_uses_bounded_reads(void) {
    uint8_t bytes[TEST_IMAGE_BYTES];
    memset(bytes, 0x5a, sizeof(bytes));
    size_t marker_offset = SCAN_CHUNK_BYTES - 7U;
    memcpy(bytes + marker_offset, RELEASE_MARKER, strlen(RELEASE_MARKER));
    memcpy(bytes + marker_offset + strlen(RELEASE_MARKER), RELEASE_ID,
           sizeof(RELEASE_ID) - 1U);
    fake_image_t image = {bytes, sizeof(bytes), 0, 0, 0};
    char result[65] = {};

    CHECK(coffee_ota_find_release_id(fake_read, &image, sizeof(bytes),
                                     result, scratch, sizeof(scratch)));
    CHECK(strcmp(result, RELEASE_ID) == 0);
    CHECK(image.calls == 2);
    CHECK(image.maximum_request == SCAN_CHUNK_BYTES);
    CHECK(image.offset == SCAN_CHUNK_BYTES * 2U);
    return true;
}

static bool test_missing_or_malformed_marker_fails(void) {
    uint8_t bytes[TEST_IMAGE_BYTES];
    char result[65] = {};
    memset(bytes, 0x5a, sizeof(bytes));
    fake_image_t image = {bytes, sizeof(bytes), 0, 0, 0};
    CHECK(!coffee_ota_find_release_id(fake_read, &image, sizeof(bytes),
                                     result, scratch, sizeof(scratch)));
    CHECK(image.calls == 3);
    CHECK(image.maximum_request == SCAN_CHUNK_BYTES);

    memset(bytes, 0x5a, sizeof(bytes));
    size_t marker_offset = SCAN_CHUNK_BYTES - 7U;
    memcpy(bytes + marker_offset, RELEASE_MARKER, strlen(RELEASE_MARKER));
    memcpy(bytes + marker_offset + strlen(RELEASE_MARKER), RELEASE_ID,
           sizeof(RELEASE_ID) - 1U);
    bytes[marker_offset + strlen(RELEASE_MARKER) + 5U] = 'g';
    image = (fake_image_t){bytes, sizeof(bytes), 0, 0, 0};
    CHECK(!coffee_ota_find_release_id(fake_read, &image, sizeof(bytes),
                                     result, scratch, sizeof(scratch)));
    CHECK(image.calls == 3);
    CHECK(image.maximum_request == SCAN_CHUNK_BYTES);
    return true;
}

static bool test_linked_scanner_literal_before_real_identity(void) {
    uint8_t bytes[TEST_IMAGE_BYTES];
    memset(bytes, 0x5a, sizeof(bytes));
    // A linked executable contains the scanner literal, including its NUL.
    memcpy(bytes + 100U, RELEASE_MARKER, sizeof(RELEASE_MARKER));
    // A malformed marker can also cross a scan boundary before the real one.
    memcpy(bytes + SCAN_CHUNK_BYTES - 7U, RELEASE_MARKER,
           sizeof(RELEASE_MARKER));
    size_t marker_offset = SCAN_CHUNK_BYTES * 2U - 60U;
    memcpy(bytes + marker_offset, RELEASE_MARKER, strlen(RELEASE_MARKER));
    memcpy(bytes + marker_offset + strlen(RELEASE_MARKER), RELEASE_ID,
           sizeof(RELEASE_ID) - 1U);
    fake_image_t image = {bytes, sizeof(bytes), 0, 0, 0};
    char result[65] = {};
    CHECK(coffee_ota_find_release_id(fake_read, &image, sizeof(bytes),
                                     result, scratch, sizeof(scratch)));
    CHECK(strcmp(result, RELEASE_ID) == 0);
    CHECK(image.calls == 3);
    CHECK(image.maximum_request == SCAN_CHUNK_BYTES);
    return true;
}

static bool test_incremental_scanner_preserves_every_split_in_identity(void) {
    uint8_t bytes[256];
    memset(bytes, 0x5a, sizeof(bytes));
    const size_t marker_offset = 32U;
    size_t marker_bytes = strlen(RELEASE_MARKER);
    memcpy(bytes + marker_offset, RELEASE_MARKER, marker_bytes);
    memcpy(bytes + marker_offset + marker_bytes, RELEASE_ID,
           sizeof(RELEASE_ID) - 1U);
    size_t end = marker_offset + marker_bytes + sizeof(RELEASE_ID) - 1U;

    for (size_t split = marker_offset + 1U; split < end; ++split) {
        coffee_ota_release_scanner_t scanner;
        char result[65] = {};
        coffee_ota_release_scanner_init(&scanner);
        CHECK(coffee_ota_release_scanner_update(&scanner, bytes, split));
        CHECK(coffee_ota_release_scanner_update(
            &scanner, bytes + split, sizeof(bytes) - split));
        CHECK(coffee_ota_release_scanner_finish(&scanner, result));
        CHECK(strcmp(result, RELEASE_ID) == 0);
    }

    coffee_ota_release_scanner_t scanner;
    char result[65] = {};
    coffee_ota_release_scanner_init(&scanner);
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        CHECK(coffee_ota_release_scanner_update(&scanner, bytes + i, 1));
    }
    CHECK(coffee_ota_release_scanner_finish(&scanner, result));
    CHECK(strcmp(result, RELEASE_ID) == 0);
    return true;
}

int main(void) {
    if (!test_marker_crossing_chunk_boundary_uses_bounded_reads() ||
        !test_missing_or_malformed_marker_fails() ||
        !test_linked_scanner_literal_before_real_identity() ||
        !test_incremental_scanner_preserves_every_split_in_identity()) {
        return 1;
    }
    puts("PASS OTA image identity chunk and streaming witnesses");
    return 0;
}
