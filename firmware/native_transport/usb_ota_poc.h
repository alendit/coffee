#ifndef COFFEE_USB_OTA_POC_H
#define COFFEE_USB_OTA_POC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_USB_OTA_POC_ID_LENGTH 64U
#define COFFEE_USB_OTA_POC_SLOT_COUNT 2U
#define COFFEE_USB_OTA_POC_MAIN_MAX_BYTES 0xE00000U
// Live receive payloads use PSRAM; SD owns the sector-sized DMA bounce buffer.
// Recovery owns a separate copy buffer outside the application's heap pressure.
#define COFFEE_USB_OTA_POC_BLOCK_BYTES (8U * 1024U)
#define COFFEE_USB_OTA_POC_SLOT0_PATH "/sd/coffee-ota/slot0.bin"
#define COFFEE_USB_OTA_POC_SLOT1_PATH "/sd/coffee-ota/slot1.bin"

typedef enum {
    COFFEE_USB_OTA_POC_GOOD = 1,
    COFFEE_USB_OTA_POC_READY = 2,
    COFFEE_USB_OTA_POC_PENDING = 3,
    COFFEE_USB_OTA_POC_ROLLBACK = 4,
} coffee_usb_ota_poc_state_t;

typedef enum {
    COFFEE_USB_OTA_POC_LOOKUP_ERROR = -1,
    COFFEE_USB_OTA_POC_LOOKUP_CORRUPT = -2,
    COFFEE_USB_OTA_POC_LOOKUP_ABSENT = 0,
    COFFEE_USB_OTA_POC_LOOKUP_PRESENT = 1,
} coffee_usb_ota_poc_lookup_t;

#pragma pack(push, 1)
typedef struct {
    uint32_t size_bytes;
    char sha256[COFFEE_USB_OTA_POC_ID_LENGTH + 1U];
    char release_id[COFFEE_USB_OTA_POC_ID_LENGTH + 1U];
} coffee_usb_ota_poc_slot_t;
#pragma pack(pop)

/* Volatile transfer expectation. Persist GOOD before opening/truncating the
 * alternate file; only finish_upload may bind this expectation into READY. */
typedef struct {
    uint32_t expected_size_bytes;
    char expected_sha256[COFFEE_USB_OTA_POC_ID_LENGTH + 1U];
    char expected_release_id[COFFEE_USB_OTA_POC_ID_LENGTH + 1U];
    uint8_t target_slot;
    uint8_t fail_candidate_boot;
} coffee_usb_ota_poc_upload_t;

typedef struct {
    uint32_t bytes_received;
    uint32_t block_bytes;
    uint8_t slot;
    uint32_t generation;
    uint64_t write_total_us;
    uint64_t fwrite_us;
    uint64_t sha_update_us;
    uint64_t storage_wait_us;
    uint64_t finish_us;
    uint64_t sync_us;
    uint64_t bulk_read_us;
    uint64_t bulk_bytes_read;
    uint64_t ack_emit_us;
    uint32_t bulk_read_calls;
    uint32_t usb_poll_count;
    uint32_t usb_yield_count;
} coffee_usb_ota_poc_receive_stats_t;

typedef struct {
    uint16_t version;
    uint16_t record_bytes;
    uint32_t source_generation;
    uint32_t bytes_read;
    uint32_t bytes_written;
    uint32_t chunk_count;
    uint32_t yield_count;
    uint8_t source_slot;
    uint8_t valid;
    uint16_t reserved;
    uint32_t padding;
    uint64_t copy_total_us;
    uint64_t erase_us;
    uint64_t sd_read_us;
    uint64_t sha_update_us;
    uint64_t flash_write_us;
    uint64_t yield_us;
} coffee_usb_ota_poc_recovery_profile_t;

// Bytes 28..31 were alignment padding in the version 1 NVS blob.
// Initialize them explicitly on every new write. Ignore on legacy reads.
#ifdef __cplusplus
static_assert(sizeof(coffee_usb_ota_poc_recovery_profile_t) == 80 &&
              offsetof(coffee_usb_ota_poc_recovery_profile_t, copy_total_us) == 32,
              "recovery profile v1");
#else
_Static_assert(sizeof(coffee_usb_ota_poc_recovery_profile_t) == 80 &&
               offsetof(coffee_usb_ota_poc_recovery_profile_t, copy_total_us) == 32,
               "recovery profile v1");
#endif

typedef struct {
    uint64_t recovery_entry_us;
    uint64_t recovery_mount_us;
    uint64_t recovery_copy_us;
    uint64_t recovery_select_us;
    uint64_t main_health_us;
    uint8_t present_mask;
    coffee_usb_ota_poc_recovery_profile_t recovery_profile;
} coffee_usb_ota_poc_diagnostics_t;

#pragma pack(push, 1)
typedef struct {
    uint8_t magic[8];
    uint16_t version;
    uint16_t record_bytes;
    uint32_t generation;
    uint8_t state;
    uint8_t good_slot;
    uint8_t fail_candidate_boot;
    uint8_t reserved;
    coffee_usb_ota_poc_slot_t slots[COFFEE_USB_OTA_POC_SLOT_COUNT];
    uint32_t crc32;
} coffee_usb_ota_poc_record_t;
#pragma pack(pop)

typedef enum {
    COFFEE_USB_OTA_POC_RECOVERY_ERROR = -1,
    COFFEE_USB_OTA_POC_RECOVERY_REBOOT_MAIN = 1,
    COFFEE_USB_OTA_POC_RECOVERY_REBOOT_RESTORED = 2,
} coffee_usb_ota_poc_recovery_result_t;

#ifndef ESP_PLATFORM
typedef struct {
    bool (*persist)(void *context,
                    const coffee_usb_ota_poc_record_t *record);
    bool (*write_main_from_slot)(void *context, uint8_t slot,
                    const coffee_usb_ota_poc_slot_t *identity);
    bool (*select_main)(void *context);
} coffee_usb_ota_poc_recovery_ops_t;
#endif

typedef enum {
    COFFEE_USB_OTA_POC_CONFIRM_REJECT = 0,
    COFFEE_USB_OTA_POC_CONFIRM_VALID_ONLY = 1,
    COFFEE_USB_OTA_POC_CONFIRM_PROMOTE = 2,
    COFFEE_USB_OTA_POC_CONFIRM_ROLLBACK = 3,
} coffee_usb_ota_poc_confirm_action_t;

uint32_t coffee_usb_ota_poc_crc32(
    const coffee_usb_ota_poc_record_t *record);
void coffee_usb_ota_poc_seal(coffee_usb_ota_poc_record_t *record);
bool coffee_usb_ota_poc_record_valid(
    const coffee_usb_ota_poc_record_t *record);
#ifndef ESP_PLATFORM
bool coffee_usb_ota_poc_record_init(
    coffee_usb_ota_poc_record_t *record, uint32_t size_bytes,
    const char *sha256, const char *release_id);
bool coffee_usb_ota_poc_begin_upload(
    coffee_usb_ota_poc_record_t *record, uint32_t expected_size_bytes,
    const char *expected_sha256, const char *expected_release_id,
    bool fail_candidate_boot, coffee_usb_ota_poc_upload_t *upload);
bool coffee_usb_ota_poc_finish_upload(
    coffee_usb_ota_poc_record_t *record,
    const coffee_usb_ota_poc_upload_t *upload, uint32_t actual_size_bytes,
    const char *actual_sha256, const char *actual_release_id);
bool coffee_usb_ota_poc_candidate_matches(
    const coffee_usb_ota_poc_record_t *record, uint32_t expected_generation,
    uint8_t expected_slot, uint32_t expected_size_bytes,
    const char *expected_sha256, const char *expected_release_id);
#endif
bool coffee_usb_ota_poc_prepare_activation(
    coffee_usb_ota_poc_record_t *record);
int32_t coffee_usb_trial_slot(const coffee_usb_ota_poc_record_t *record,
                              bool running_main_slot, const char *release);
#ifndef ESP_PLATFORM
bool coffee_usb_ota_poc_runtime_release_matches(
    const char *expected_release_id, const char *embedded_release_id);
#endif
bool coffee_usb_ota_poc_should_hold_candidate_boot(
    const coffee_usb_ota_poc_record_t *record, bool running_main_slot,
    bool pending_verify);
#ifndef ESP_PLATFORM
coffee_usb_ota_poc_confirm_action_t coffee_usb_ota_poc_confirm(
    const coffee_usb_ota_poc_record_t *record,
    const char *runtime_release_id,
    coffee_usb_ota_poc_record_t *updated_record);
coffee_usb_ota_poc_confirm_action_t coffee_usb_ota_poc_confirm_for_command(
    const coffee_usb_ota_poc_record_t *record,
    const char *command_release_id, const char *embedded_release_id,
    coffee_usb_ota_poc_record_t *updated_record);
coffee_usb_ota_poc_recovery_result_t coffee_usb_ota_poc_recovery_step(
    coffee_usb_ota_poc_record_t *record,
    const coffee_usb_ota_poc_recovery_ops_t *ops, void *context);
coffee_usb_ota_poc_recovery_result_t coffee_recover_slots(
    coffee_usb_ota_poc_record_t *record, uint8_t *scratch, uint32_t capacity);
#endif

#ifdef __cplusplus
}
#endif

#endif
