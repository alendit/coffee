#include "recovery_image_verifier.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_image_format.h"
#include "mbedtls/sha256.h"
#include "ota_image_identity.h"
#include "recovery_platform.h"

#ifndef COFFEE_OTA_VERIFY_FREAD
#define COFFEE_OTA_VERIFY_FREAD fread
#endif

static bool update_integrity(
    mbedtls_sha256_context *record_hash,
    mbedtls_sha256_context *appended_hash, bool appended_hash_active,
    coffee_ota_release_scanner_t *release_scanner,
    const uint8_t *bytes, size_t byte_count, bool include_appended_hash) {
    if (mbedtls_sha256_update(record_hash, bytes, byte_count) != 0 ||
        (appended_hash_active && include_appended_hash &&
         mbedtls_sha256_update(appended_hash, bytes, byte_count) != 0)) {
        return false;
    }
    return coffee_ota_release_scanner_update(release_scanner, bytes,
                                             byte_count);
}

bool coffee_recovery_verify_image_file(
    const char *path, uint32_t expected_size, const char *expected_sha256,
    const char *expected_release_id, uint8_t *scratch, size_t scratch_bytes,
    coffee_recovery_image_yield_fn yield, void *yield_context,
    const char **failure_reason) {
    const char *failure = "file size/stat";
    FILE *file = NULL;
    bool ok = false;
    mbedtls_sha256_context record_hash;
    mbedtls_sha256_context appended_hash;
    mbedtls_sha256_init(&record_hash);
    mbedtls_sha256_init(&appended_hash);

    if (path == NULL || expected_sha256 == NULL || expected_release_id == NULL ||
        scratch == NULL || scratch_bytes == 0) {
        failure = "invalid verifier arguments";
        goto done;
    }
    if (scratch_bytes < 16U) {
        failure = "scratch buffer too small";
        goto done;
    }
    struct stat info;
    if (stat(path, &info) != 0 || info.st_size < (off_t)sizeof(esp_image_header_t) ||
        (uint64_t)info.st_size != expected_size) {
        goto done;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        failure = "file open";
        goto done;
    }

    failure = "file hash initialization";
    if (mbedtls_sha256_starts(&record_hash, 0) != 0) goto done;
    coffee_ota_release_scanner_t release_scanner;
    coffee_ota_release_scanner_init(&release_scanner);
    esp_image_header_t header = {};
    failure = "image header";
    if (COFFEE_OTA_VERIFY_FREAD(&header, 1, sizeof(header), file) !=
            sizeof(header) ||
        header.magic != ESP_IMAGE_HEADER_MAGIC || header.segment_count == 0 ||
        header.segment_count > ESP_IMAGE_MAX_SEGMENTS) {
        goto done;
    }
    if (header.hash_appended && mbedtls_sha256_starts(&appended_hash, 0) != 0) {
        failure = "appended image hash initialization";
        goto done;
    }
    if (!update_integrity(&record_hash, &appended_hash,
                          header.hash_appended != 0, &release_scanner,
                          (const uint8_t *)&header, sizeof(header), true)) {
        failure = "image integrity update";
        goto done;
    }

    uint32_t offset = sizeof(header);
    uint32_t processed_bytes = 0;
    uint32_t next_yield_bytes = COFFEE_RECOVERY_YIELD_INTERVAL_BYTES;
    uint8_t checksum = 0xEF;
    ok = true;
    for (uint8_t segment = 0; ok && segment < header.segment_count; ++segment) {
        esp_image_segment_header_t segment_header = {};
        failure = "segment bounds/read";
        if (offset > expected_size ||
            expected_size - offset < sizeof(segment_header) ||
            COFFEE_OTA_VERIFY_FREAD(&segment_header, 1, sizeof(segment_header),
                                    file) != sizeof(segment_header)) {
            ok = false;
            break;
        }
        if (!update_integrity(&record_hash, &appended_hash,
                              header.hash_appended != 0, &release_scanner,
                              (const uint8_t *)&segment_header,
                              sizeof(segment_header), true)) {
            failure = "image integrity update";
            ok = false;
            break;
        }
        offset += sizeof(segment_header);
        if (offset > expected_size || segment_header.data_len == 0 ||
            segment_header.data_len > expected_size - offset) {
            ok = false;
            break;
        }
        uint32_t remaining = segment_header.data_len;
        while (remaining != 0) {
            size_t want = remaining < scratch_bytes ? remaining : scratch_bytes;
            size_t count = COFFEE_OTA_VERIFY_FREAD(scratch, 1, want, file);
            if (count != want) {
                failure = "segment bounds/read";
                ok = false;
                break;
            }
            if (!update_integrity(&record_hash, &appended_hash,
                                  header.hash_appended != 0, &release_scanner,
                                  scratch, count, true)) {
                failure = "image integrity update";
                ok = false;
                break;
            }
            for (size_t i = 0; i < count; ++i) checksum ^= scratch[i];
            remaining -= (uint32_t)count;
            offset += (uint32_t)count;
            processed_bytes += (uint32_t)count;
            if (yield != NULL && coffee_recovery_progress_due(
                    processed_bytes, &next_yield_bytes)) {
                yield(yield_context);
            }
        }
    }

    uint32_t padded = (offset + 16U) & ~15U;
    if (ok) {
        uint32_t padding = padded - offset;
        failure = "image checksum";
        if (padding == 0 || padded > expected_size ||
            COFFEE_OTA_VERIFY_FREAD(scratch, 1, padding, file) != padding ||
            scratch[padding - 1] != checksum) {
            ok = false;
        } else if (!update_integrity(&record_hash, &appended_hash,
                                     header.hash_appended != 0,
                                     &release_scanner, scratch, padding, true)) {
            failure = "image integrity update";
            ok = false;
        }
    }
    offset = padded;
    if (ok && header.hash_appended) {
        uint8_t expected_hash[32], actual_hash[32];
        failure = "appended image hash";
        if (expected_size - offset < sizeof(expected_hash) ||
            COFFEE_OTA_VERIFY_FREAD(expected_hash, 1, sizeof(expected_hash),
                                    file) != sizeof(expected_hash) ||
            mbedtls_sha256_finish(&appended_hash, actual_hash) != 0 ||
            memcmp(expected_hash, actual_hash, sizeof(actual_hash)) != 0) {
            ok = false;
        } else {
            if (!update_integrity(&record_hash, &appended_hash, false,
                                  &release_scanner, expected_hash,
                                  sizeof(expected_hash), false)) {
                failure = "image integrity update";
                ok = false;
            }
            offset += sizeof(expected_hash);
        }
    }
    if (ok && offset != expected_size) {
        failure = "image extent";
        ok = false;
    }
    if (ok) {
        uint8_t digest[32];
        char actual_sha256[65], release_id[65];
        static const char hex[] = "0123456789abcdef";
        failure = "file digest";
        if (mbedtls_sha256_finish(&record_hash, digest) != 0) {
            ok = false;
        } else {
            for (size_t i = 0; i < sizeof(digest); ++i) {
                actual_sha256[2 * i] = hex[digest[i] >> 4];
                actual_sha256[2 * i + 1] = hex[digest[i] & 0x0f];
            }
            actual_sha256[64] = '\0';
            if (strcmp(actual_sha256, expected_sha256) != 0) {
                failure = "file digest mismatch";
                ok = false;
            } else if (!coffee_ota_release_scanner_finish(
                           &release_scanner, release_id) ||
                       strcmp(release_id, expected_release_id) != 0) {
                failure = "release identity";
                ok = false;
            }
        }
    }

done:
    mbedtls_sha256_free(&record_hash);
    mbedtls_sha256_free(&appended_hash);
    if (file != NULL && fclose(file) != 0 && ok) {
        failure = "file close";
        ok = false;
    }
    if (failure_reason != NULL) *failure_reason = ok ? NULL : failure;
    return ok;
}
