// Platform substitute for the real NVS calls. The fixtures seed raw
// blobs and observe only committed values. Opening twice without closing
// the previous namespace fails the witness.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
typedef uint32_t nvs_handle_t;
typedef int esp_err_t;
enum { NVS_READONLY, NVS_READWRITE, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_NVS_TYPE_MISMATCH };
static struct {
    bool open, diagnostic, write;
    int availability;
    coffee_usb_ota_poc_record_t slots;
    coffee_usb_ota_poc_diagnostics_t counters;
    char counter[16];
    uint64_t value;
    bool pending;
} kv;
enum kv_fault {
    KV_OK, KV_MISSING_KEY, KV_WRONG_LENGTH, KV_MISSING_AFTER_SIZE, KV_PARTIAL,
    KV_BAD_CRC, KV_BAD_PROFILE, KV_MISSING_COUNTER, KV_SET_FAILED
};
static enum kv_fault kv_fault;
static int nvs_open(const char *name, int write, nvs_handle_t *out) {
    assert(!kv.open);
    memset(&kv, 0, sizeof(kv));
    kv.diagnostic = !strcmp(name, "usb_poc_diag");
    assert(kv.diagnostic || !strcmp(name, "coffee_usb_poc"));
    kv.write = write == NVS_READWRITE;
    if (!kv.write) {
        if (kv.diagnostic) {
#ifdef KV_STORAGE
            seed_diagnostics(&kv.counters);
#else
            assert(0);
#endif
        } else {
#ifdef KV_READER
            kv.availability = seed_slots(&kv.slots);
            if (!kv.availability) return ESP_ERR_NVS_NOT_FOUND;
            if (kv.availability != 1 && kv.availability != -2) return -1;
#else
            assert(0);
#endif
        }
    }
    kv.open = true;
    *out = 41;
    return 0;
}

static int nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len) {
    assert(h == 41 && kv.open && !kv.write);
    if (kv.diagnostic) {
        assert(!strcmp(key, "copy_profile") && *len == sizeof(kv.counters.recovery_profile));
        if (kv_fault == KV_BAD_PROFILE) kv.counters.recovery_profile.reserved = 1;
        memcpy(out, &kv.counters.recovery_profile, *len);
        return 0;
    }
    assert(!strcmp(key, "slots"));
    if (kv.availability == -2) return ESP_ERR_NVS_TYPE_MISMATCH;
    if (kv_fault == KV_MISSING_KEY) return ESP_ERR_NVS_NOT_FOUND;
    if (!out) {
        *len = sizeof(kv.slots) - (kv_fault == KV_WRONG_LENGTH);
        return 0;
    }
    assert(*len == sizeof(kv.slots));
    if (kv_fault == KV_MISSING_AFTER_SIZE) return ESP_ERR_NVS_NOT_FOUND;
    if (kv_fault == KV_BAD_CRC) kv.slots.crc32 ^= 1;
    if (kv_fault == KV_PARTIAL) --*len;
    memcpy(out, &kv.slots, *len);
    return 0;
}

int nvs_get_u64(nvs_handle_t h, const char *key, uint64_t *out) {
    assert(h == 41 && kv.open && !kv.write && kv.diagnostic);
    if (!strcmp(key, "rec_entry_us")) *out = kv.counters.recovery_entry_us;
    else if (!strcmp(key, "rec_mount_us")) *out = kv.counters.recovery_mount_us;
    else if (!strcmp(key, "rec_copy_us")) {
        if (kv_fault == KV_MISSING_COUNTER) return ESP_ERR_NVS_NOT_FOUND;
        *out = kv.counters.recovery_copy_us;
    } else if (!strcmp(key, "rec_select_us")) *out = kv.counters.recovery_select_us;
    else if (!strcmp(key, "main_health_us")) *out = kv.counters.main_health_us;
    else return ESP_ERR_NVS_NOT_FOUND;
    return 0;
}

int nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t size) {
    assert(h == 41 && kv.open && kv.write && !kv.pending);
    if (kv_fault == KV_SET_FAILED) return -1;
    if (kv.diagnostic) {
        assert(!strcmp(key, "copy_profile") && size == sizeof(kv.counters.recovery_profile));
        memcpy(&kv.counters.recovery_profile, value, size);
    } else {
        assert(!strcmp(key, "slots") && size == sizeof(kv.slots));
        memcpy(&kv.slots, value, size);
    }
    kv.pending = true;
    return 0;
}
int nvs_set_u64(nvs_handle_t h, const char *key, uint64_t value) {
    assert(h == 41 && kv.open && kv.write && kv.diagnostic && !kv.pending);
    assert(*key && strlen(key) < sizeof(kv.counter));
    strcpy(kv.counter, key);
    kv.value = value;
    kv.pending = true;
    return 0;
}
int nvs_commit(nvs_handle_t h) {
    assert(h == 41 && kv.open && kv.write && kv.pending);
    kv.pending = false;
#ifdef KV_WRITER
    if (!kv.diagnostic) return commit_authority(&kv.slots) ? 0 : -1;
    if (*kv.counter) return commit_counter(kv.counter, kv.value) ? 0 : -1;
#ifdef KV_PROFILE
    return commit_profile(&kv.counters.recovery_profile) ? 0 : -1;
#endif
#endif
    assert(0);
    return -1;
}
void nvs_close(nvs_handle_t h) {
    assert(h == 41 && kv.open && !kv.pending);
    kv.open = false;
}
#define COFFEE_NVS_HOST
#include "usb_ota_poc_nvs.c"
#ifdef __cplusplus
}
#endif
