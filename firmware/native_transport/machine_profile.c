#include "machine_profile.h"

#include <stdlib.h>

#include "esp_partition.h"
#include "lib/littlefs/lfs2.h"
#include "mbedtls/sha256.h"

enum { BLOCK_BYTES = 4096, CACHE_BYTES = 128, PROFILE_BYTES = 4096 };

// Mount only before the VM starts, with explicit scratch space and no write
// access. The regular /flash mount remains the sole filesystem owner after boot.
static int read_block(const struct lfs2_config *cfg, lfs2_block_t block,
                      lfs2_off_t offset, void *data, lfs2_size_t size) {
    if (block >= cfg->block_count || offset > BLOCK_BYTES ||
        size > BLOCK_BYTES - offset) return LFS2_ERR_IO;
    return esp_partition_read(cfg->context, block * BLOCK_BYTES + offset,
                              data, size) == ESP_OK ? 0 : LFS2_ERR_IO;
}

static int reject_program(const struct lfs2_config *cfg, lfs2_block_t block,
                          lfs2_off_t offset, const void *data, lfs2_size_t size) {
    (void)cfg; (void)block; (void)offset; (void)data; (void)size;
    return LFS2_ERR_IO;
}

static int reject_erase(const struct lfs2_config *cfg, lfs2_block_t block) {
    (void)cfg; (void)block;
    return LFS2_ERR_IO;
}

static int sync_read_only(const struct lfs2_config *cfg) {
    (void)cfg;
    return 0;
}

static int read_profile(const esp_partition_t *partition, char *bytes) {
    uint8_t read_cache[CACHE_BYTES], prog_cache[CACHE_BYTES], lookahead[16];
    uint8_t file_cache[CACHE_BYTES];
    const struct lfs2_config cfg = {
        .context = (void *)partition, .read = read_block,
        .prog = reject_program, .erase = reject_erase, .sync = sync_read_only,
        .read_size = 16, .prog_size = 16, .block_size = BLOCK_BYTES,
        .block_count = partition->size / BLOCK_BYTES, .block_cycles = -1,
        .cache_size = CACHE_BYTES, .lookahead_size = sizeof(lookahead),
        .read_buffer = read_cache, .prog_buffer = prog_cache,
        .lookahead_buffer = lookahead,
    };
    const struct lfs2_file_config file_cfg = {.buffer = file_cache};
    lfs2_t fs;
    lfs2_file_t file;
    if (lfs2_mount(&fs, &cfg) < 0) return -1;
    int size = -1;
    if (lfs2_file_opencfg(&fs, &file, "hardware.json", LFS2_O_RDONLY, &file_cfg) == 0) {
        size = lfs2_file_read(&fs, &file, bytes, PROFILE_BYTES + 1);
        if (lfs2_file_close(&fs, &file) < 0) size = -1;
    }
    if (lfs2_unmount(&fs) < 0) return -1;
    return size;
}

bool coffee_machine_profile_load(coffee_uart_config_t ports[2], char revision[65]) {
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "vfs");
    if (!partition) return false;
    char *bytes = malloc(PROFILE_BYTES + 1);
    if (!bytes) return false;
    int size = read_profile(partition, bytes);
    bool ok = false;
    if (size > 0 && size <= PROFILE_BYTES) {
        uint8_t hash[32];
        if (coffee_machine_profile_decode((const uint8_t *)bytes, (size_t)size, ports) &&
            mbedtls_sha256((const uint8_t *)bytes, size, hash, 0) == 0) {
            static const char hex[] = "0123456789abcdef";
            for (unsigned i = 0; i < sizeof(hash); ++i) {
                revision[2 * i] = hex[hash[i] >> 4];
                revision[2 * i + 1] = hex[hash[i] & 15];
            }
            revision[64] = '\0';
            ok = true;
        }
    }
    free(bytes);
    return ok;
}
