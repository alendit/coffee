// Production-extracted cached diagnostics publication and snapshot.
#include "usb_ota_poc_nvs.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

static int s_lock = 0;
static coffee_usb_ota_poc_diagnostics_t s_usb_ota_poc_diagnostics = {};
static uint32_t s_nvs_read_calls = 0;
static uint32_t s_nvs_write_calls = 0;
static uint64_t s_nvs_written_health_us = 0;

#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

extern "C" void coffee_usb_ota_poc_nvs_diagnostics_read(
    coffee_usb_ota_poc_diagnostics_t *diagnostics) {
    (void)diagnostics;
    ++s_nvs_read_calls;
}

extern "C" bool coffee_usb_ota_poc_nvs_diagnostic_write(
    const char *key, uint64_t value) {
    assert(strcmp(key, "main_health_us") == 0);
    ++s_nvs_write_calls;
    s_nvs_written_health_us = value;
    return true;
}

// COFFEE_PUBLISH_USB_OTA_POC_DIAGNOSTICS
// COFFEE_REFRESH_USB_OTA_POC_MAIN_HEALTH
// COFFEE_USB_OTA_POC_DIAGNOSTICS_GETTER

int main() {
    coffee_usb_ota_poc_diagnostics_t recovered = {};
    recovered.recovery_entry_us = 11;
    recovered.recovery_mount_us = 22;
    recovered.recovery_copy_us = 33;
    recovered.recovery_select_us = 44;
    recovered.main_health_us = 55;
    recovered.present_mask = 0x1f;
    recovered.recovery_profile.version = 1;
    recovered.recovery_profile.record_bytes =
        sizeof(recovered.recovery_profile);
    recovered.recovery_profile.source_generation = 8;
    recovered.recovery_profile.source_slot = 1;
    recovered.recovery_profile.bytes_read = 2048;
    recovered.recovery_profile.bytes_written = 2048;
    recovered.recovery_profile.chunk_count = 1;
    recovered.recovery_profile.erase_us = 3;
    recovered.recovery_profile.sd_read_us = 4;
    recovered.recovery_profile.sha_update_us = 5;
    recovered.recovery_profile.flash_write_us = 6;
    recovered.recovery_profile.valid = 1;
    publish_usb_ota_poc_diagnostics(&recovered);

    coffee_usb_ota_poc_diagnostics_t snapshot = {};
    assert(coffee_data_plane_usb_ota_poc_diagnostics(&snapshot));
    assert(snapshot.recovery_entry_us == 11);
    assert(snapshot.recovery_mount_us == 22);
    assert(snapshot.recovery_copy_us == 33);
    assert(snapshot.recovery_select_us == 44);
    assert(snapshot.main_health_us == 55);
    assert(snapshot.present_mask == 0x1f);
    assert(snapshot.recovery_profile.valid == 1);
    assert(snapshot.recovery_profile.source_generation == 8);
    assert(snapshot.recovery_profile.source_slot == 1);
    assert(snapshot.recovery_profile.sd_read_us == 4);
    assert(s_nvs_read_calls == 0);

    refresh_usb_ota_poc_main_health_diagnostic(99);
    assert(s_nvs_write_calls == 1 && s_nvs_written_health_us == 99);
    assert(coffee_data_plane_usb_ota_poc_diagnostics(&snapshot));
    assert(snapshot.main_health_us == 99);
    assert(snapshot.present_mask == 0x1f);

    for (unsigned i = 0; i < 8; ++i) {
        assert(coffee_data_plane_usb_ota_poc_diagnostics(&snapshot));
    }
    assert(s_nvs_read_calls == 0);
    assert(s_nvs_write_calls == 1);
    std::puts("cached diagnostics snapshots avoid NVS reads and refresh health");
    return 0;
}
