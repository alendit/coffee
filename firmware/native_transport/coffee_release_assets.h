#ifndef COFFEE_RELEASE_ASSETS_H
#define COFFEE_RELEASE_ASSETS_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *path;
    uint32_t offset;
    uint32_t length;
} coffee_release_asset_t;

extern const uint8_t coffee_release_payload[];
extern const size_t coffee_release_payload_size;
extern const coffee_release_asset_t coffee_release_assets[];
extern const size_t coffee_release_asset_count;

bool coffee_release_asset_find(const char *path, const uint8_t **bytes, size_t *length);

#ifdef __cplusplus
}
#endif

#endif
