#include "recovery_image_verifier.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_image_format.h"
#include "mbedtls/sha256.h"
#define COFFEE_OTA_RELEASE_MARKER "COFFEE_RELEASE_ID:"
#define COFFEE_OTA_RELEASE_MARKER_BYTES (sizeof(COFFEE_OTA_RELEASE_MARKER) - 1)
#define COFFEE_OTA_RELEASE_ID_DIGITS 64

#define PAYLOAD_BYTES 70000U
#define TEST_RELEASE_ID \
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static size_t s_read_bytes;
static size_t s_stop_after_bytes;
static unsigned s_yield_count;

size_t test_counted_fread(void *buffer, size_t size, size_t count,
                          FILE *stream) {
    if (size != 0) {
        if (s_read_bytes >= s_stop_after_bytes) return 0;
        size_t remaining = s_stop_after_bytes - s_read_bytes;
        if (count > remaining / size) count = remaining / size;
    }
    size_t read_count = fread(buffer, size, count, stream);
    s_read_bytes += size * read_count;
    return read_count;
}

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #expression); \
        return false; \
    } \
} while (0)

static bool digest_hex(const uint8_t *bytes, size_t length, char output[65]) {
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[32];
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool ok = mbedtls_sha256_starts(&context, 0) == 0 &&
              mbedtls_sha256_update(&context, bytes, length) == 0 &&
              mbedtls_sha256_finish(&context, digest) == 0;
    mbedtls_sha256_free(&context);
    if (!ok) return false;
    for (size_t i = 0; i < sizeof(digest); ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    output[64] = '\0';
    return true;
}

static size_t write_image(const char *path, bool appended_hash,
                          bool bad_checksum, bool bad_appended_hash,
                          bool truncate_data, char whole_sha256[65]) {
    uint8_t bytes[PAYLOAD_BYTES + 128];
    memset(bytes, 0x5a, sizeof(bytes));
    esp_image_header_t header = {};
    header.magic = ESP_IMAGE_HEADER_MAGIC;
    header.segment_count = 1;
    header.hash_appended = appended_hash;
    memcpy(bytes, &header, sizeof(header));

    size_t offset = sizeof(header);
    esp_image_segment_header_t segment = {
        .load_addr = 0x3f400020,
        .data_len = PAYLOAD_BYTES,
    };
    memcpy(bytes + offset, &segment, sizeof(segment));
    offset += sizeof(segment);
    for (size_t i = 0; i < PAYLOAD_BYTES; ++i) {
        bytes[offset + i] = (uint8_t)(i * 31U + 7U);
    }
    const size_t marker_offset = 2048U - 8U;
    memcpy(bytes + offset + marker_offset, COFFEE_OTA_RELEASE_MARKER,
           COFFEE_OTA_RELEASE_MARKER_BYTES);
    memcpy(bytes + offset + marker_offset + COFFEE_OTA_RELEASE_MARKER_BYTES,
           TEST_RELEASE_ID, COFFEE_OTA_RELEASE_ID_DIGITS);

    uint8_t checksum = 0xEF;
    for (size_t i = 0; i < PAYLOAD_BYTES; ++i) checksum ^= bytes[offset + i];
    offset += PAYLOAD_BYTES;
    size_t padded = (offset + 16U) & ~15U;
    memset(bytes + offset, 0, padded - offset);
    bytes[padded - 1] = checksum;
    if (bad_checksum) bytes[padded - 1] ^= 1U;
    offset = padded;

    if (appended_hash) {
        uint8_t appended[32];
        mbedtls_sha256_context context;
        mbedtls_sha256_init(&context);
        bool hash_ok = mbedtls_sha256_starts(&context, 0) == 0 &&
                       mbedtls_sha256_update(&context, bytes, offset) == 0 &&
                       mbedtls_sha256_finish(&context, appended) == 0;
        mbedtls_sha256_free(&context);
        if (!hash_ok) return 0;
        memcpy(bytes + offset, appended, sizeof(appended));
        if (bad_appended_hash) bytes[offset + 3] ^= 0x80U;
        offset += sizeof(appended);
    }

    size_t file_bytes = truncate_data ? sizeof(header) + sizeof(segment) + 3000U :
        offset;
    if (!digest_hex(bytes, file_bytes, whole_sha256)) return 0;
    FILE *file = fopen(path, "wb");
    if (file == NULL) return 0;
    bool written = fwrite(bytes, 1, file_bytes, file) == file_bytes;
    if (fclose(file) != 0) written = false;
    return written ? file_bytes : 0;
}

static bool verify(const char *path, size_t bytes, const char *sha256,
                   const char *release_id, const char *expected_failure,
                   size_t read_limit) {
    uint8_t scratch[2048];
    const char *failure = NULL;
    s_read_bytes = 0;
    s_stop_after_bytes = read_limit;
    s_yield_count = 0;
    bool ok = coffee_recovery_verify_image_file(
        path, (uint32_t)bytes, sha256, release_id, scratch, sizeof(scratch), &failure);
    if (expected_failure == NULL) {
        CHECK(ok);
        CHECK(failure == NULL);
    } else {
        CHECK(!ok);
        CHECK(failure != NULL);
        CHECK(strcmp(failure, expected_failure) == 0);
    }
    return true;
}

void coffee_recovery_yield_image(void) {
    ++s_yield_count;
}

static bool verify_with_yield(const char *path, size_t bytes,
                              const char *sha256) {
    uint8_t scratch[2048];
    const char *failure = NULL;
    s_read_bytes = 0;
    s_stop_after_bytes = SIZE_MAX;
    s_yield_count = 0;
    bool ok = coffee_recovery_verify_image_file(
        path, (uint32_t)bytes, sha256, TEST_RELEASE_ID, scratch,
        sizeof(scratch), &failure);
    CHECK(ok);
    CHECK(failure == NULL);
    CHECK(s_read_bytes == bytes);
    CHECK(s_yield_count == 1);
    return true;
}

static bool test_minimum_scratch_size(const char *path) {
    char digest[65];
    size_t bytes = write_image(path, false, false, false, false, digest);
    CHECK(bytes != 0);

    uint8_t scratch[16];
    const char *failure = NULL;
    s_read_bytes = 0;
    s_stop_after_bytes = SIZE_MAX;
    CHECK(coffee_recovery_verify_image_file(
        path, (uint32_t)bytes, digest, TEST_RELEASE_ID, scratch, sizeof(scratch), &failure));
    CHECK(failure == NULL);
    CHECK(s_read_bytes == bytes);

    uint8_t too_small[15];
    failure = NULL;
    s_read_bytes = 0;
    CHECK(!coffee_recovery_verify_image_file(
        path, (uint32_t)bytes, digest, TEST_RELEASE_ID, too_small,
        sizeof(too_small), &failure));
    CHECK(failure != NULL);
    CHECK(strcmp(failure, "scratch buffer too small") == 0);
    CHECK(s_read_bytes == 0);
    return true;
}

static bool test_single_pass_with_and_without_appended_hash(const char *path) {
    for (unsigned appended = 0; appended <= 1; ++appended) {
        char digest[65];
        size_t bytes = write_image(path, appended != 0, false, false, false,
                                   digest);
        CHECK(bytes != 0);
        CHECK(verify_with_yield(path, bytes, digest));
    }
    return true;
}

static bool test_distinct_integrity_failures(const char *path) {
    char digest[65];
    size_t bytes = write_image(path, false, false, false, false, digest);
    CHECK(bytes != 0);
    CHECK(verify(path, bytes, "0000000000000000000000000000000000000000000000000000000000000000",
                 TEST_RELEASE_ID, "file digest mismatch", SIZE_MAX));
    CHECK(s_read_bytes == bytes);
    CHECK(verify(path, bytes, digest,
                 "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
                 "release identity", SIZE_MAX));
    CHECK(s_read_bytes == bytes);

    bytes = write_image(path, true, false, false, false, digest);
    CHECK(bytes > 33);
    CHECK(verify(path, bytes, digest, TEST_RELEASE_ID, "appended image hash",
                 bytes - 1));
    CHECK(s_read_bytes == bytes - 1);
    CHECK(verify(path, bytes, digest, TEST_RELEASE_ID, "image checksum",
                 bytes - 33));
    CHECK(s_read_bytes == bytes - 33);
    CHECK(verify(path, bytes, digest, TEST_RELEASE_ID, "image header",
                 sizeof(esp_image_header_t) - 1));
    CHECK(verify_with_yield(path, bytes, digest));

    bytes = write_image(path, false, true, false, false, digest);
    CHECK(bytes != 0);
    CHECK(verify(path, bytes, digest, TEST_RELEASE_ID, "image checksum",
                 SIZE_MAX));

    bytes = write_image(path, true, false, true, false, digest);
    CHECK(bytes != 0);
    CHECK(verify(path, bytes, digest, TEST_RELEASE_ID, "appended image hash",
                 SIZE_MAX));
    CHECK(s_read_bytes == bytes);

    bytes = write_image(path, false, false, false, false, digest);
    CHECK(bytes != 0);
    size_t short_read_after = sizeof(esp_image_header_t) +
                              sizeof(esp_image_segment_header_t) + 3000U;
    CHECK(verify(path, bytes, digest, TEST_RELEASE_ID, "segment bounds/read",
                 short_read_after));
    CHECK(s_read_bytes == short_read_after);

    bytes = write_image(path, false, false, false, true, digest);
    CHECK(bytes != 0);
    CHECK(verify(path, bytes, digest, TEST_RELEASE_ID, "segment bounds/read",
                 SIZE_MAX));
    CHECK(s_read_bytes < bytes);

    bytes = write_image(path, false, false, false, false, digest);
    CHECK(bytes != 0);
    CHECK(verify(path, bytes + 1, digest, TEST_RELEASE_ID, "file size/stat",
                 SIZE_MAX));
    CHECK(s_read_bytes == 0);
    return true;
}

int main(int argc, char **argv) {
    if (argc == 6 && strcmp(argv[1], "--verify") == 0) {
        char *end = NULL;
        unsigned long long expected_size = strtoull(argv[3], &end, 10);
        if (end == argv[3] || *end != '\0' || expected_size > UINT32_MAX) {
            return 2;
        }
        uint8_t scratch[2048];
        const char *failure = NULL;
        s_read_bytes = 0;
        s_stop_after_bytes = SIZE_MAX;
        bool ok = coffee_recovery_verify_image_file(
            argv[2], (uint32_t)expected_size, argv[4], argv[5], scratch,
            sizeof(scratch), &failure);
        if (!ok || s_read_bytes != expected_size) {
            fprintf(stderr, "verify failed after %zu bytes: %s\n", s_read_bytes,
                    failure == NULL ? "read count mismatch" : failure);
            return 1;
        }
        printf("verified %zu bytes in one pass; release=%s\n", s_read_bytes,
               argv[5]);
        return 0;
    }
    if (argc != 2) return 2;
    if (!test_single_pass_with_and_without_appended_hash(argv[1]) ||
        !test_minimum_scratch_size(argv[1]) ||
        !test_distinct_integrity_failures(argv[1])) return 1;
    remove(argv[1]);
    return 0;
}
