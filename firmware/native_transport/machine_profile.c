#include "machine_profile.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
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

static const cJSON *field(const cJSON *object, const char *name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

static bool text_is(const cJSON *item, const char *value) {
    return cJSON_IsString(item) && strcmp(item->valuestring, value) == 0;
}

static int integer(const cJSON *object, const char *name) {
    const cJSON *item = field(object, name);
    return cJSON_IsNumber(item) && item->valuedouble == item->valueint ?
        item->valueint : -1;
}

static bool uart_config(const cJSON *item, int id, coffee_uart_config_t *out) {
    if (!cJSON_IsObject(item) || cJSON_GetArraySize(item) != 11 ||
        !text_is(field(item, "kind"), "uart") ||
        !cJSON_IsTrue(field(item, "enabled")) || integer(item, "id") != id ||
        !cJSON_IsBool(field(item, "invert_rx")) ||
        !cJSON_IsBool(field(item, "invert_tx"))) return false;
    const cJSON *parity = field(item, "parity");
    *out = (coffee_uart_config_t){
        .id = id, .rx = integer(item, "rx"), .tx = integer(item, "tx"),
        .baudrate = integer(item, "baudrate"), .bits = integer(item, "bits"),
        .parity = cJSON_IsNull(parity) ? -1 : text_is(parity, "even") ? 0 :
                  text_is(parity, "odd") ? 1 : -2,
        .stop = integer(item, "stop"),
        .invert_rx = cJSON_IsTrue(field(item, "invert_rx")),
        .invert_tx = cJSON_IsTrue(field(item, "invert_tx")),
    };
    return true;
}

static bool admit(const cJSON *root, coffee_uart_config_t ports[2]) {
    const cJSON *interfaces = field(root, "interfaces");
    const cJSON *i2c = field(interfaces, "external_i2c");
    if (!cJSON_IsObject(root) || cJSON_GetArraySize(root) != 5 ||
        integer(root, "schema_version") != 1 || !text_is(field(root, "mode"), "bench") ||
        !cJSON_IsTrue(field(root, "machine_io_enabled")) ||
        !text_is(field(root, "uart_basis"),
            "Bianca 9600 8N1 inverted RX/TX; unverified for Victoria") ||
        !cJSON_IsObject(interfaces) || cJSON_GetArraySize(interfaces) != 3 ||
        !uart_config(field(interfaces, "lcc"), 0, &ports[0]) ||
        !uart_config(field(interfaces, "gicar"), 1, &ports[1]) ||
        !cJSON_IsObject(i2c) || cJSON_GetArraySize(i2c) != 5 ||
        !text_is(field(i2c, "kind"), "i2c") || !cJSON_IsFalse(field(i2c, "enabled")) ||
        integer(i2c, "frequency") < 10000 || integer(i2c, "frequency") > 400000)
        return false;
    uint64_t pins = (1ULL << 1) | (1ULL << 2) | (1ULL << 6) | (1ULL << 7) |
                    (1ULL << 8) | (1ULL << 9) | (1ULL << 10) | (1ULL << 17) | (1ULL << 18);
    const int reserved[] = {integer(i2c, "sda"), integer(i2c, "scl")};
    for (unsigned i = 0; i < 2; ++i) {
        int pin = reserved[i];
        if (pin < 0 || pin >= 64 || !(pins & (1ULL << pin))) return false;
        pins &= ~(1ULL << pin);
    }
    return coffee_validate_uart_pair(ports, pins, 1200, 115200);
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
        bytes[size] = '\0';
        // The schema has exactly five objects and no arrays. Bound parser
        // recursion even on corrupt flash before entering cJSON.
        unsigned objects = 0;
        bool quoted = false;
        for (int i = 0; i < size; ++i) {
            const char ch = bytes[i];
            // All schema strings are fixed ASCII literals. Reject escapes,
            // embedded NULs and cJSON's permissive floating point syntax.
            if (ch == '\\' || ch == '\0') goto done;
            if (ch == '"') quoted = !quoted;
            if (quoted) continue;
            if (ch == '{' && ++objects > 5) goto done;
            if (ch == '[' || ch == '.' || ch == '-' || ch == '+') goto done;
            if (ch >= '0' && ch <= '9') {
                if (ch == '0' && bytes[i + 1] >= '0' && bytes[i + 1] <= '9') goto done;
                while (bytes[i + 1] >= '0' && bytes[i + 1] <= '9') ++i;
                if (bytes[i + 1] == 'e' || bytes[i + 1] == 'E') goto done;
            }
        }
        cJSON *root = cJSON_ParseWithOpts(bytes, NULL, true);
        uint8_t hash[32];
        if (root && admit(root, ports) &&
            mbedtls_sha256((const uint8_t *)bytes, size, hash, 0) == 0) {
            static const char hex[] = "0123456789abcdef";
            for (unsigned i = 0; i < sizeof(hash); ++i) {
                revision[2 * i] = hex[hash[i] >> 4];
                revision[2 * i + 1] = hex[hash[i] & 15];
            }
            revision[64] = '\0';
            ok = true;
        }
        cJSON_Delete(root);
    }
done:
    free(bytes);
    return ok;
}
