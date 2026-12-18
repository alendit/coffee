#ifndef COFFEE_OTA_TRANSACTION_H
#define COFFEE_OTA_TRANSACTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_OTA_ID_HEX_LENGTH 64
#define COFFEE_OTA_MAIN_SLOT_BYTES 0xE00000U

typedef enum {
    COFFEE_OTA_PHASE_EMPTY = 0,
    COFFEE_OTA_PHASE_STAGED = 1,
    COFFEE_OTA_PHASE_BACKUP_VERIFIED = 2,
    COFFEE_OTA_PHASE_MAIN_COPYING = 3,
    COFFEE_OTA_PHASE_MAIN_VERIFIED = 4,
    COFFEE_OTA_PHASE_MAIN_SELECTED = 5,
    COFFEE_OTA_PHASE_MAIN_CONFIRMED = 6,
    COFFEE_OTA_PHASE_RESTORE_COPYING = 7,
    COFFEE_OTA_PHASE_RESTORE_VERIFIED = 8,
    COFFEE_OTA_PHASE_RESTORE_SELECTED = 9,
    COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED = 10,
    COFFEE_OTA_PHASE_MAIN_CONFIRMING = 11,
    COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING = 12,
} coffee_ota_phase_t;

typedef enum {
    COFFEE_OTA_IMAGE_CANDIDATE = 1,
    COFFEE_OTA_IMAGE_BACKUP = 2,
} coffee_ota_image_t;

typedef enum {
    COFFEE_OTA_SLOT_UNKNOWN = 0,
    COFFEE_OTA_SLOT_NEW = 1,
    COFFEE_OTA_SLOT_PENDING_VERIFY = 2,
    COFFEE_OTA_SLOT_VALID = 3,
    COFFEE_OTA_SLOT_INVALID = 4,
    COFFEE_OTA_SLOT_ABORTED = 5,
} coffee_ota_slot_state_t;

typedef enum {
    COFFEE_OTA_RESULT_ERROR = -1,
    COFFEE_OTA_RESULT_WAIT = 0,
    COFFEE_OTA_RESULT_REBOOT_MAIN = 1,
    COFFEE_OTA_RESULT_REBOOT_RESTORED = 2,
    COFFEE_OTA_RESULT_DONE_MAIN = 3,
    COFFEE_OTA_RESULT_DONE_RESTORED = 4,
} coffee_ota_result_t;

typedef enum {
    COFFEE_OTA_ERROR_NONE = 0,
    COFFEE_OTA_ERROR_RECORD,
    COFFEE_OTA_ERROR_PHASE,
    COFFEE_OTA_ERROR_CANDIDATE_INVALID,
    COFFEE_OTA_ERROR_BACKUP_INVALID,
    COFFEE_OTA_ERROR_COPY,
    COFFEE_OTA_ERROR_FLASH_VERIFY,
    COFFEE_OTA_ERROR_BOOT_SELECT,
    COFFEE_OTA_ERROR_JOURNAL,
    COFFEE_OTA_ERROR_RELEASE_ID,
    COFFEE_OTA_ERROR_CALLBACK,
} coffee_ota_error_t;

typedef enum {
    COFFEE_OTA_STATE_LOOKUP_ERROR = -1,
    COFFEE_OTA_STATE_LOOKUP_ABSENT = 0,
    COFFEE_OTA_STATE_LOOKUP_PRESENT = 1,
} coffee_ota_state_lookup_t;

typedef enum {
    COFFEE_OTA_UNTRACKED_BOOT_ERROR = -1,
    COFFEE_OTA_UNTRACKED_BOOT_NOOP = 0,
} coffee_ota_untracked_boot_t;

#pragma pack(push, 1)
typedef struct {
    uint8_t magic[8];
    uint16_t version;
    uint16_t record_bytes;
    uint32_t generation;
    uint8_t phase;
    uint8_t reserved[3];
    uint32_t candidate_bytes;
    uint32_t backup_bytes;
    char transaction_id[COFFEE_OTA_ID_HEX_LENGTH + 1];
    char previous_release_id[COFFEE_OTA_ID_HEX_LENGTH + 1];
    char candidate_release_id[COFFEE_OTA_ID_HEX_LENGTH + 1];
    char candidate_sha256[COFFEE_OTA_ID_HEX_LENGTH + 1];
    char backup_sha256[COFFEE_OTA_ID_HEX_LENGTH + 1];
    uint32_t crc32;
} coffee_ota_record_t;
#pragma pack(pop)

#ifndef ESP_PLATFORM
/* Host differential harness only. The recovery image calls drivers directly.
 * persist must write one journal slot, flush it to the SD card, read it back,
 * and verify its CRC before returning true. Image callbacks must verify the
 * complete file identity. Copy callbacks erase/write only ota_0; they never
 * touch the journal or backup file. */
typedef struct {
    bool (*persist)(void *context, const coffee_ota_record_t *record);
    bool (*verify_file)(void *context, coffee_ota_image_t image,
                        const coffee_ota_record_t *record);
    bool (*copy_file_to_main)(void *context, coffee_ota_image_t image,
                              const coffee_ota_record_t *record);
    bool (*verify_main)(void *context, coffee_ota_image_t image,
                        const coffee_ota_record_t *record);
    bool (*select_main)(void *context);
    bool (*mark_running_valid)(void *context);
} coffee_ota_ops_t;
#endif

uint32_t coffee_ota_record_crc32(const coffee_ota_record_t *record);
void coffee_ota_record_seal(coffee_ota_record_t *record);
bool coffee_ota_record_valid(const coffee_ota_record_t *record);
coffee_ota_state_lookup_t coffee_ota_classify_state_lookup(
    int result, int success_code, int not_found_code);
coffee_ota_untracked_boot_t coffee_ota_untracked_boot_decision(
    bool journal_files_present, const coffee_ota_record_t *record);
bool coffee_ota_record_select(const coffee_ota_record_t *slot0,
                              const coffee_ota_record_t *slot1,
                              coffee_ota_record_t *selected,
                              unsigned *selected_slot);

bool coffee_ota_record_init(coffee_ota_record_t *record,
                            const char *transaction_id,
                            const char *previous_release_id,
                            const char *candidate_release_id,
                            uint32_t candidate_bytes,
                            const char *candidate_sha256);
#ifndef ESP_PLATFORM
bool coffee_ota_record_set_backup(coffee_ota_record_t *record,
                                  uint32_t backup_bytes,
                                  const char *backup_sha256,
                                  const coffee_ota_ops_t *ops,
                                  void *context);

coffee_ota_result_t coffee_ota_recovery_step(
    coffee_ota_record_t *record, coffee_ota_slot_state_t main_state,
    const char *main_release_id, const coffee_ota_ops_t *ops, void *context,
    coffee_ota_error_t *error);

coffee_ota_result_t coffee_ota_confirm_running_main(
    coffee_ota_record_t *record, const char *running_release_id,
    const coffee_ota_ops_t *ops, void *context, coffee_ota_error_t *error);

#endif

#ifdef __cplusplus
}
#endif

#endif
