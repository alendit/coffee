#include "coffee_release_assets.h"
#include <string.h>

bool coffee_release_asset_find(const char *path, const uint8_t **bytes, size_t *length) {
    if (path == NULL || bytes == NULL || length == NULL) return false;
    *bytes = NULL;
    *length = 0;
    for (size_t i = 0; i < coffee_release_asset_count; ++i) {
        const coffee_release_asset_t *asset = &coffee_release_assets[i];
        if (strcmp(path, asset->path) != 0) continue;
        if (asset->offset > coffee_release_payload_size ||
                asset->length > coffee_release_payload_size - asset->offset) return false;
        *bytes = coffee_release_payload + asset->offset;
        *length = asset->length;
        return true;
    }
    return false;
}
