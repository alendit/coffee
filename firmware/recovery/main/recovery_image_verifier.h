#ifndef COFFEE_RECOVERY_IMAGE_VERIFIER_H
#define COFFEE_RECOVERY_IMAGE_VERIFIER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void coffee_recovery_yield_image(void);

#ifndef ESP_PLATFORM
// Host boundary for checking complete release bundles.
bool coffee_recovery_verify_image_file(
    const char *path, uint32_t expected_size, const char *expected_sha256,
    const char *expected_release_id, uint8_t *scratch, size_t scratch_bytes,
    const char **failure_reason);
#endif

#endif
