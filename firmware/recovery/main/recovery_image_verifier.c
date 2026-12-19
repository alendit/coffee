#include "recovery_image_verifier.h"

#include <stdio.h>
#include <sys/stat.h>

#include "esp_image_format.h"
#include "mbedtls/sha256.h"

#ifndef COFFEE_OTA_VERIFY_FREAD
#define COFFEE_OTA_VERIFY_FREAD fread
#endif

_Static_assert(ESP_IMAGE_HEADER_MAGIC == 0xe9 && ESP_IMAGE_MAX_SEGMENTS == 16 &&
               sizeof(esp_image_header_t) == 24 &&
               offsetof(esp_image_header_t, magic) == 0 &&
               offsetof(esp_image_header_t, segment_count) == 1 &&
               offsetof(esp_image_header_t, hash_appended) == 23 &&
               sizeof(esp_image_segment_header_t) == 8 &&
               offsetof(esp_image_segment_header_t, data_len) == 4,
               "ESP image wire format changed");
_Static_assert(sizeof(mbedtls_sha256_context) <= 120 &&
               _Alignof(mbedtls_sha256_context) <= 8,
               "enlarge the Rust SHA workspace");

uint32_t coffee_image_stat(const char *path) {
    struct stat info;
    if (stat(path, &info) != 0 || info.st_size < 0 ||
        (uint64_t)info.st_size > UINT32_MAX) return 0;
    return (uint32_t)info.st_size;
}

FILE *coffee_image_open(const char *path) { return fopen(path, "rb"); }
size_t coffee_image_read(FILE *file, uint8_t *out, size_t count) {
    return COFFEE_OTA_VERIFY_FREAD(out, 1, count, file);
}
bool coffee_image_close(FILE *file) { return fclose(file) == 0; }

bool coffee_image_hash_start(mbedtls_sha256_context *ctx) {
    mbedtls_sha256_init(ctx);
    return mbedtls_sha256_starts(ctx, 0) == 0;
}
bool coffee_image_hash_update(mbedtls_sha256_context *ctx,
                              const uint8_t *bytes, size_t count) {
    return mbedtls_sha256_update(ctx, bytes, count) == 0;
}
bool coffee_image_hash_end(mbedtls_sha256_context *ctx, uint8_t *digest) {
    return mbedtls_sha256_finish(ctx, digest) == 0;
}
void coffee_image_hash_free(mbedtls_sha256_context *ctx) {
    mbedtls_sha256_free(ctx);
}
