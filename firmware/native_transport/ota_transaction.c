#include "ota_transaction.h"

/* Opaque Rust transaction storage. All callbacks return before the next
 * command. The two images expose different platform capabilities. */
typedef struct { uint8_t bytes[10]; } transaction_t;
_Static_assert(sizeof(coffee_ota_record_t) == 357, "OTA journal format");
_Static_assert(offsetof(coffee_ota_record_t, crc32) == 353, "OTA CRC extent");

extern bool coffee_ota_begin(transaction_t *, const coffee_ota_record_t *,
                            int32_t, const char *, bool);
extern int32_t coffee_ota_advance(transaction_t *, coffee_ota_record_t *,
                                 coffee_ota_record_t *, bool);
extern bool coffee_ota_prepare_backup(const coffee_ota_record_t *, uint32_t,
                                     const char *, coffee_ota_record_t *);

bool coffee_ota_record_set_backup(coffee_ota_record_t *record,
                                  uint32_t backup_bytes,
                                  const char *backup_sha256,
                                  const coffee_ota_ops_t *ops,
                                  void *context) {
    coffee_ota_record_t next;
    if (!ops || !ops->persist || !ops->verify_file ||
        !coffee_ota_prepare_backup(record, backup_bytes, backup_sha256, &next) ||
        !ops->verify_file(context, COFFEE_OTA_IMAGE_BACKUP, &next) ||
        !ops->persist(context, &next)) return false;
    *record = next;
    return true;
}

enum {
    CHECK_CANDIDATE = 13, CHECK_BACKUP, WRITE_CANDIDATE, WRITE_BACKUP,
    VERIFY_CANDIDATE, VERIFY_BACKUP, SELECT_SLOT, MARK_VALID, PERSIST,
};

static coffee_ota_result_t fail(coffee_ota_error_t *out, coffee_ota_error_t error) {
    if (out != NULL) *out = error;
    return COFFEE_OTA_RESULT_ERROR;
}

// Each image exposes only its own effects. Specialize at the two
// entry points so an absent callback never enters the linked dispatch.
static inline __attribute__((always_inline))
coffee_ota_result_t ota_run_plan(coffee_ota_record_t *record,
        coffee_ota_slot_state_t slot, const char *release, bool confirming,
        const coffee_ota_ops_t *ops, void *context, coffee_ota_error_t *error) {
    transaction_t owner;
    if (!coffee_ota_begin(&owner, record, slot, release, confirming))
        return fail(error, COFFEE_OTA_ERROR_RECORD);
    coffee_ota_record_t staged = {0};
    bool success = true;
    // At most eight synchronous commands and a final receipt.
    for (unsigned i = 0; i <= 8; ++i) {
        const int32_t op = coffee_ota_advance(&owner, record, &staged, success);
        if (op < 0) return fail(error, (coffee_ota_error_t)-op);
        if (op <= COFFEE_OTA_RESULT_DONE_RESTORED) {
            if (error != NULL) *error = COFFEE_OTA_ERROR_NONE;
            return (coffee_ota_result_t)op;
        }
        if (i == 8) return fail(error, COFFEE_OTA_ERROR_CALLBACK);
        if (op == PERSIST) {
            success = ops->persist(context, &staged);
            continue;
        }
        if (confirming) {
            if (op != MARK_VALID) return fail(error, COFFEE_OTA_ERROR_CALLBACK);
            success = ops->mark_running_valid(context);
            continue;
        }
        switch (op) {
        case CHECK_CANDIDATE:
        case CHECK_BACKUP:
            success = ops->verify_file(context, op == CHECK_CANDIDATE ?
                COFFEE_OTA_IMAGE_CANDIDATE : COFFEE_OTA_IMAGE_BACKUP, record);
            break;
        case WRITE_CANDIDATE:
        case WRITE_BACKUP:
            success = ops->copy_file_to_main(context, op == WRITE_CANDIDATE ?
                COFFEE_OTA_IMAGE_CANDIDATE : COFFEE_OTA_IMAGE_BACKUP, record);
            break;
        case VERIFY_CANDIDATE:
        case VERIFY_BACKUP:
            success = ops->verify_main(context, op == VERIFY_CANDIDATE ?
                COFFEE_OTA_IMAGE_CANDIDATE : COFFEE_OTA_IMAGE_BACKUP, record);
            break;
        case SELECT_SLOT:
            success = ops->select_main(context);
            break;
        default:
            return fail(error, COFFEE_OTA_ERROR_CALLBACK);
        }
    }
    return fail(error, COFFEE_OTA_ERROR_CALLBACK);
}

coffee_ota_result_t coffee_ota_recovery_step(
    coffee_ota_record_t *record, coffee_ota_slot_state_t main_state,
    const char *main_release_id, const coffee_ota_ops_t *ops, void *context,
    coffee_ota_error_t *error) {
    if (!ops || !ops->persist || !ops->verify_file ||
        !ops->copy_file_to_main || !ops->verify_main || !ops->select_main)
        return fail(error, COFFEE_OTA_ERROR_RECORD);
    return ota_run_plan(record, main_state, main_release_id, false, ops, context, error);
}

coffee_ota_result_t coffee_ota_confirm_running_main(
    coffee_ota_record_t *record, const char *running_release_id,
    const coffee_ota_ops_t *ops, void *context, coffee_ota_error_t *error) {
    if (!ops || !ops->persist || !ops->mark_running_valid)
        return fail(error, COFFEE_OTA_ERROR_RECORD);
    return ota_run_plan(record, COFFEE_OTA_SLOT_UNKNOWN, running_release_id, true,
        ops, context, error);
}
