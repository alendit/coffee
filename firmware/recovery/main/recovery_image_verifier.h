#ifndef COFFEE_RECOVERY_IMAGE_VERIFIER_H
#define COFFEE_RECOVERY_IMAGE_VERIFIER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*coffee_recovery_image_yield_fn)(void *context);

bool coffee_recovery_verify_image_file(
    const char *path, uint32_t expected_size, const char *expected_sha256,
    const char *expected_release_id, uint8_t *scratch, size_t scratch_bytes,
    coffee_recovery_image_yield_fn yield, void *yield_context,
    const char **failure_reason);

#endif
