// Production recovery owner, real slot file and deterministic partition and SHA drivers.
#include "usb_ota_poc.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_SIZE -2
#define IMAGE_CHUNK_BYTES 16384

struct esp_partition_t {
    uint32_t size;
};

struct mbedtls_sha256_context {
    std::vector<uint8_t> bytes;
    bool active;
};

static const size_t kImageBytes = 67585;
static uint8_t s_image[70000];
static uint8_t s_flash[100000];
static char s_slot_path[128];
static esp_partition_t s_partition = {sizeof(s_flash)};
static const esp_partition_t *s_main_partition = &s_partition;
static uint8_t s_image_scratch[IMAGE_CHUNK_BYTES];
static uint32_t selected;
static bool reject_erase, reject_close, reject_selection;
static uint32_t persists;
static coffee_usb_ota_poc_record_t durable;
static uint64_t s_clock_us = 100;
static uint32_t s_erase_calls = 0;
static uint32_t s_read_calls = 0;
static uint32_t s_hash_calls = 0;
static uint32_t s_write_calls = 0;
static uint32_t s_yield_calls = 0;
static uint32_t s_profile_write_calls = 0;
static uint32_t s_copy_diagnostic_calls = 0;
static uint32_t s_fail_write_call = 0;
static uint32_t s_fail_read_call = 0;
static uint32_t s_fail_hash_call = 0;
static std::string s_order;
static coffee_usb_ota_poc_recovery_profile_t s_saved_profile = {};

static size_t (*s_real_fread)(void *, size_t, size_t, FILE *) = &fread;
#define fread test_fread
static size_t test_fread(void *destination, size_t size, size_t count,
                         FILE *source) {
    ++s_read_calls;
    s_order.push_back('R');
    s_clock_us += 10;
    if (s_read_calls == s_fail_read_call && count > 1) {
        return s_real_fread(destination, size, count - 1U, source);
    }
    return s_real_fread(destination, size, count, source);
}

static uint64_t esp_timer_get_time(void) { return s_clock_us; }
extern "C" void coffee_recovery_yield_image(void) {
    ++s_yield_calls;
    s_order.push_back('Y');
    s_clock_us += 100;
}

static const char *usb_poc_slot_path(uint8_t slot) {
    return slot == 0 ? s_slot_path : NULL;
}

extern "C" uint32_t coffee_recover_phase(const char *) { return 4096; }
extern "C" void coffee_boot_save(uint32_t, const char *, const char *) { assert(false); }
extern "C" void coffee_boot_warning(const char *, uint32_t) { assert(false); }

extern "C" bool coffee_usb_ota_poc_nvs_recovery_profile_write(
    const coffee_usb_ota_poc_recovery_profile_t *profile) {
    // NVS writes the entire v1 record, including the former padding.
    const auto *bytes = reinterpret_cast<const uint8_t *>(profile);
    assert(profile->record_bytes == 80 && !bytes[28] && !bytes[29] && !bytes[30] && !bytes[31]);
    ++s_profile_write_calls;
    s_saved_profile = *profile;
    return true;
}

extern "C" bool coffee_usb_ota_poc_nvs_diagnostic_write(const char *key, uint64_t value) {
    if (!strcmp(key, "rec_select_us")) return true;
    assert(strcmp(key, "rec_copy_us") == 0);
    assert(value > 0);
    ++s_copy_diagnostic_calls;
    return true;
}

static esp_err_t esp_partition_erase_range(const esp_partition_t *partition,
                                          size_t offset, size_t size) {
    assert(partition == s_main_partition);
    assert(offset == 0 && size % 4096U == 0 && size <= sizeof(s_flash));
    if (persists) assert(persists == 2 && durable.state == COFFEE_USB_OTA_POC_ROLLBACK);
    ++s_erase_calls;
    s_order.push_back('E');
    s_clock_us += 50;
    if (reject_erase) return ESP_FAIL;
    memset(s_flash, 0xff, size);
    return ESP_OK;
}

static esp_err_t esp_partition_write(const esp_partition_t *partition,
                                     size_t offset, const void *data,
                                     size_t size) {
    assert(partition == s_main_partition);
    assert(offset + size <= sizeof(s_flash));
    ++s_write_calls;
    s_order.push_back('W');
    s_clock_us += 20;
    if (s_write_calls == s_fail_write_call) return ESP_FAIL;
    memcpy(s_flash + offset, data, size);
    return ESP_OK;
}

static void mbedtls_sha256_init(mbedtls_sha256_context *context) {
    context->bytes.clear();
    context->active = false;
}

static int mbedtls_sha256_starts(mbedtls_sha256_context *context, int is384) {
    if (is384) return -1;
    context->bytes.clear();
    context->active = true;
    return 0;
}

static int mbedtls_sha256_update(mbedtls_sha256_context *context,
                                 const unsigned char *data, size_t size) {
    ++s_hash_calls;
    s_order.push_back('H');
    s_clock_us += 5;
    if (!context->active || s_hash_calls == s_fail_hash_call) return -1;
    context->bytes.insert(context->bytes.end(), data, data + size);
    return 0;
}

static void test_digest(const uint8_t *bytes, size_t size, uint8_t digest[32]) {
    memset(digest, 0, 32);
    for (size_t i = 0; i < size; ++i) {
        const size_t index = i % 32U;
        digest[index] = static_cast<uint8_t>(digest[index] * 33U ^ bytes[i]);
    }
}

static int mbedtls_sha256_finish(mbedtls_sha256_context *context,
                                 unsigned char digest[32]) {
    if (!context->active) return -1;
    test_digest(context->bytes.data(), context->bytes.size(), digest);
    context->active = false;
    return 0;
}

static void mbedtls_sha256_free(mbedtls_sha256_context *context) {
    context->bytes.clear();
    context->active = false;
}

extern "C" bool coffee_usb_ota_poc_nvs_persist(const coffee_usb_ota_poc_record_t *record) {
    assert(coffee_usb_ota_poc_record_valid(record));
    durable = *record;
    ++persists;
    return true;
}
static bool select_main(void) {
    ++selected;
    return !reject_selection;
}
static int close_source(FILE *file) {
    const auto rc = fclose(file);
    return reject_close ? -1 : rc;
}
#define fclose close_source
extern "C" {
#include "recovery_slot_io.inc.h"
}
#undef fclose
#undef fread

static void prepare_file(size_t size) {
    char template_path[] = "/tmp/coffee-recovery-profile-XXXXXX";
    int descriptor = mkstemp(template_path);
    assert(descriptor >= 0);
    FILE *output = fdopen(descriptor, "wb");
    assert(output != NULL);
    assert(fwrite(s_image, 1, size, output) == size);
    assert(fclose(output) == 0);
    snprintf(s_slot_path, sizeof(s_slot_path), "%s", template_path);
}

static void make_identity(coffee_usb_ota_poc_slot_t *identity, size_t size) {
    memset(identity, 0, sizeof(*identity));
    identity->size_bytes = static_cast<uint32_t>(size);
    uint8_t digest[32];
    char hex[] = "0123456789abcdef";
    test_digest(s_image, size, digest);
    for (size_t i = 0; i < sizeof(digest); ++i) {
        identity->sha256[2U * i] = hex[digest[i] >> 4U];
        identity->sha256[2U * i + 1U] = hex[digest[i] & 0x0fU];
    }
    memset(identity->release_id, 'a', 64);
}

static void reset_witness() {
    memset(s_flash, 0, sizeof(s_flash));
    reject_close = reject_erase = reject_selection = false;
    selected = persists = 0;
    memset(&s_saved_profile, 0, sizeof(s_saved_profile));
    s_clock_us = 100;
    s_erase_calls = s_read_calls = s_hash_calls = s_write_calls = 0;
    s_yield_calls = s_profile_write_calls = s_copy_diagnostic_calls = 0;
    s_fail_write_call = s_fail_read_call = s_fail_hash_call = 0;
    s_order.clear();
}

int main() {
    for (size_t i = 0; i < sizeof(s_image); ++i) {
        s_image[i] = static_cast<uint8_t>(i * 31U + 7U);
    }
    const size_t size = kImageBytes;
    prepare_file(size);
    coffee_usb_ota_poc_slot_t identity = {};
    make_identity(&identity, size);
    coffee_usb_ota_poc_record_t good;
    assert(coffee_usb_ota_poc_record_init(&good, size, identity.sha256, identity.release_id));
    good.generation = 9;
    coffee_usb_ota_poc_seal(&good);
    auto copy = [&]() {
        auto boot = good;
        const auto result = coffee_recover_slots(&boot, s_image_scratch, sizeof(s_flash));
        assert(!recovery_hash.active && !persists);
        return result == COFFEE_USB_OTA_POC_RECOVERY_REBOOT_RESTORED;
    };

    reset_witness();
    assert(copy());
    assert(s_erase_calls == 1 && selected == 1);
    assert(s_read_calls == (size + IMAGE_CHUNK_BYTES - 1U) /
                            IMAGE_CHUNK_BYTES);
    assert(s_hash_calls == s_read_calls);
    assert(s_write_calls == s_read_calls);
    assert(s_yield_calls == 1);
    assert(s_order[0] == 'E');
    assert(s_order.find("RHW") != std::string::npos);
    assert(s_profile_write_calls == 1 && s_copy_diagnostic_calls == 1);
    assert(s_saved_profile.valid == 1 && s_saved_profile.version == 1);
    assert(s_saved_profile.source_generation == 9 &&
           s_saved_profile.source_slot == 0);
    assert(s_saved_profile.bytes_read == size);
    assert(s_saved_profile.bytes_written == ((size + 3U) & ~3U));
    assert(s_saved_profile.chunk_count == s_read_calls);
    assert(s_saved_profile.yield_count == 1);
    assert(s_saved_profile.erase_us == 50);
    assert(s_saved_profile.sd_read_us == s_read_calls * 10U);
    assert(s_saved_profile.sha_update_us == s_hash_calls * 5U);
    assert(s_saved_profile.flash_write_us == s_write_calls * 20U);
    assert(s_saved_profile.yield_us == 100);
    assert(s_saved_profile.copy_total_us > s_saved_profile.erase_us);
    for (size_t i = 0; i < size; ++i) assert(s_flash[i] == s_image[i]);
    assert(s_flash[size] == 0xff);

    reset_witness();
    s_fail_write_call = 2;
    assert(!copy());
    assert(s_erase_calls == 1 && s_write_calls == 2);
    assert(s_profile_write_calls == 1 && s_copy_diagnostic_calls == 1);
    assert(s_saved_profile.valid == 1 && s_saved_profile.chunk_count == 1);
    assert(s_saved_profile.bytes_written == IMAGE_CHUNK_BYTES);

    reset_witness();
    s_fail_read_call = 2;
    assert(!copy());
    assert(s_erase_calls == 1 && s_read_calls == 2 && s_write_calls == 1);
    assert(s_profile_write_calls == 1 && s_saved_profile.valid == 1);
    assert(s_saved_profile.bytes_read < size);

    reset_witness();
    s_fail_hash_call = 2;
    assert(!copy());
    assert(s_erase_calls == 1 && s_read_calls == 2 && s_hash_calls == 2);
    assert(s_write_calls == 1 && s_profile_write_calls == 1);
    assert(s_saved_profile.valid == 1 && s_saved_profile.chunk_count == 1);
    reset_witness();
    reject_erase = true;
    assert(!copy() && !selected && !s_read_calls && s_profile_write_calls == 1);

    reset_witness();
    reject_close = true;
    assert(!copy() && !selected && s_saved_profile.bytes_read == size);

    reset_witness();
    reject_selection = true;
    assert(!copy() && selected == 1);

    // A missing candidate after a durable pending generation must fall
    // back to a durable rollback before erasing for the known-good copy.
    reset_witness();
    auto ready = good;
    coffee_usb_ota_poc_upload_t upload;
    char alternate[65] = {};
    memset(alternate, 'b', 64);
    assert(coffee_usb_ota_poc_begin_upload(&ready, size, identity.sha256, alternate, false, &upload));
    assert(coffee_usb_ota_poc_finish_upload(&ready, &upload, size, identity.sha256, alternate));
    const auto generation = ready.generation;
    assert(coffee_recover_slots(&ready, s_image_scratch, sizeof(s_flash))
           == COFFEE_USB_OTA_POC_RECOVERY_REBOOT_RESTORED);
    assert(persists == 2 && selected == 1 && s_erase_calls == 1);
    assert(durable.generation == generation + 2 && durable.state == COFFEE_USB_OTA_POC_ROLLBACK);
    assert(s_saved_profile.source_generation == generation && s_saved_profile.source_slot == 0);

    reset_witness();
    good.slots[0].sha256[0] = good.slots[0].sha256[0] == '0' ? '1' : '0';
    coffee_usb_ota_poc_seal(&good);
    assert(!copy() && !selected && s_saved_profile.bytes_read == size);
    reset_witness();
    assert(truncate(s_slot_path, size - 1) == 0);
    assert(!copy() && !s_erase_calls && !selected);
    unlink(s_slot_path);
    return 0;
}
