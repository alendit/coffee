// Board and partition substitutes for the full, synchronous recovery entry.
extern void coffee_recovery_run(void);
extern void reset_board(bool low);
extern unsigned board_mounts(void);

static uint64_t esp_timer_get_time(void) { return 53; }
static const char *usb_poc_slot_path(uint8_t slot) { return slot == 0 ? good_path : NULL; }
static int esp_partition_erase_range(const esp_partition_t *p, uint32_t at, uint32_t length) {
    assert(p == &partition && !at && length <= sizeof(flash));
    ++erases;
    memset(flash, 0xff, length);
    return ESP_OK;
}
static int esp_partition_write(const esp_partition_t *p, uint32_t at,
                               const void *bytes, uint32_t length) {
    assert(p == &partition && at + length <= sizeof(flash) && erases);
    memcpy(flash + at, bytes, length);
    return ESP_OK;
}
#include "recovery_slot_io.inc.h"

static bool console_ok, confirm_ok, recovery_slot, layout_ok;
static int inspection;
static unsigned loads, confirms, restarts, flushes, failures, delays;
static uint32_t watermark = 4096;
static unsigned warnings, saved;
static bool diagnostics;
static char last_phase[64], last_error[64];
bool coffee_boot_startup(uint32_t *handle) {
    if (diagnostics) *handle = 7;
    return diagnostics;
}
void coffee_boot_save(uint32_t handle, const char *phase, const char *message) {
    assert(diagnostics && handle == 7 && *phase);
    if (!saved) assert(!strcmp(phase, "startup") && !*message);
    ++saved;
    assert(strlen(phase) < sizeof(last_phase) && strlen(message) < sizeof(last_error));
    strcpy(last_phase, phase);
    strcpy(last_error, message);
}
uint32_t coffee_recover_phase(const char *phase) {
    assert(phase && *phase);
    if (diagnostics) assert(!strcmp(phase, last_phase) && !*last_error);
    return watermark;
}
void coffee_boot_warning(const char *phase, uint32_t reserve) {
    assert(*phase && reserve == 2048 && watermark < reserve && !warnings);
    ++warnings;
}
bool coffee_boot_console(void) { return console_ok; }
void coffee_boot_delay(uint32_t ms) { delays += ms; }
int32_t coffee_boot_running(bool *valid) { *valid = recovery_slot; return inspection; }
bool coffee_boot_confirm(void) { ++confirms; return confirm_ok; }
uint32_t coffee_boot_layout(void) { return layout_ok ? partition.size : 0; }
void coffee_boot_loaded(const coffee_usb_ota_poc_record_t *r) {
    assert(coffee_usb_ota_poc_record_valid(r));
}
void coffee_boot_failure(const char *phase, const char *message) {
    assert(*phase && *message);
    if (diagnostics) assert(!strcmp(last_phase, phase) && !strcmp(last_error, message));
    ++failures;
}
void coffee_boot_flush(uint32_t ms) { assert(ms == 200); ++flushes; }
void coffee_boot_restart(void) { assert(delays == 600); ++restarts; }

coffee_usb_ota_poc_lookup_t seed_slots(coffee_usb_ota_poc_record_t *r) {
    assert(board_mounts() == 1);
    ++loads;
    if (lookup == 1) *r = authority;
    return (coffee_usb_ota_poc_lookup_t)lookup;
}
bool commit_authority(const coffee_usb_ota_poc_record_t *r) {
    authority = *r;
    return true;
}
bool commit_profile(
        const coffee_usb_ota_poc_recovery_profile_t *profile) {
    assert(profile->valid && profile->bytes_read);
    return true;
}
bool commit_counter(const char *key, uint64_t value) {
    assert(key && *key && value == 0);
    return true;
}

#define KV_READER
#define KV_WRITER
#define KV_PROFILE
#include "usb_nvs_host.h"

static void ready(void) {
    reset_board(false);
    console_ok = confirm_ok = recovery_slot = layout_ok = true;
    inspection = 1;
    lookup = 0;
    confirms = restarts = failures = loads = flushes = delays = 0;
    diagnostics = true;
    warnings = saved = 0;
    watermark = 2048;
    last_phase[0] = last_error[0] = 0;
}

static void stopped(void) {
    coffee_recovery_run();
    assert(failures == 1 && !restarts && !loads && !board_mounts());
    assert(flushes == (unsigned)console_ok);
}

static void replay_boot(void) {
    unsigned before = begins;
    ready(); console_ok = false; stopped();
    assert(saved == 2 && !strcmp(last_phase, "usb-console-init"));
    ready(); diagnostics = false; watermark = 2047; inspection = -1; stopped();
    assert(warnings == 1 && !saved);
    ready(); inspection = -1; stopped();
    ready(); confirm_ok = false; stopped(); assert(confirms == 1);
    ready(); recovery_slot = false; stopped();
    ready(); layout_ok = false; stopped();
    ready(); reset_board(true); stopped();

    // A readable journal exists. Neither corrupt nor inaccessible NVS
    // permits reaching it or touching the main partition.
    for (int result = -2; result <= 2; result++) {
        if (result == 0 || result == 1) continue;
        ready();
        lookup = result;
        coffee_recovery_run();
        assert(confirms == 1 && loads == 1 && failures == 1 && flushes == 1);
        assert(!restarts && !erases && begins == before);
    }
    for (int fault = KV_WRONG_LENGTH; fault <= KV_BAD_CRC; ++fault) {
        ready();
        kv_fault = (enum kv_fault)fault;
        lookup = 1;
        coffee_recovery_run();
        assert(!kv.open && failures == 1 && !erases && begins == before && !restarts);
    }
    kv_fault = KV_OK;
    ready();
    assert(rename(good_path, "offline") == 0);
    coffee_recovery_run();
    assert(failures == 1 && !warnings);
    assert(!strcmp(last_phase, "transaction-step-result"));
    assert(!strcmp(last_error, "transaction step failed (4): file size/stat"));
    assert(!restarts && flushes == 1 && begins == before);
    assert(rename("offline", good_path) == 0);

    ready(); inspection = 0; watermark = 1024;
    coffee_recovery_run();
    assert(!confirms && !failures && !flushes && restarts == 1);
    assert(begins == before + 1 && !erases);
    assert(warnings == 1 && !strcmp(last_phase, "main-selected-for-reboot"));
    uint32_t generation = durable().generation;
    ready(); lookup = 1;
    coffee_recovery_run();
    assert(confirms == 1 && restarts == 1 && !failures && !flushes);
    assert(!warnings && !strcmp(last_phase, "usb-poc-good-main-selected"));
    assert(erases == 1 && begins == before + 1 && durable().generation == generation);
    assert(memcmp(flash + 32 + 65529 + 18, "bbbbbbbb", 8) == 0);
}
