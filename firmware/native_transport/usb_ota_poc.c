#include "usb_ota_poc.h"

// Synchronous platform actions. Rust owns validation, both state machines,
// journal generations and the decision to retry with the previous image.
extern bool coffee_usb_ota_can_activate(
    const coffee_usb_ota_poc_record_t *record, const char *release);
enum {
    START = 0, SAVE_PENDING = 3, SAVE_ROLLBACK, WRITE_CANDIDATE,
    WRITE_GOOD, SELECT_CANDIDATE, SELECT_GOOD
};
extern int32_t coffee_usb_ota_next(coffee_usb_ota_poc_record_t *record,
    coffee_usb_ota_poc_record_t *proposed, int32_t previous, bool ok);

bool coffee_usb_ota_poc_activate_from_main(
    const coffee_usb_ota_poc_record_t *record,
    const char *embedded_release_id,
    coffee_usb_ota_poc_select_recovery_fn select_recovery, void *context) {
    return select_recovery != NULL &&
           coffee_usb_ota_can_activate(record, embedded_release_id) &&
           select_recovery(context);
}

coffee_usb_ota_poc_recovery_result_t coffee_usb_ota_poc_recovery_step(
    coffee_usb_ota_poc_record_t *record,
    const coffee_usb_ota_poc_recovery_ops_t *ops, void *context) {
    if (!record || !ops || !ops->persist || !ops->write_main_from_slot ||
        !ops->select_main) return COFFEE_USB_OTA_POC_RECOVERY_ERROR;

    coffee_usb_ota_poc_record_t proposed;
    int32_t command = START;
    bool ok = true;
    // The longest route is save, write and select twice, then return.
    for (unsigned i = 0; i < 7; ++i) {
        command = coffee_usb_ota_next(record, &proposed, command, ok);
        switch (command) {
            case SAVE_PENDING:
            case SAVE_ROLLBACK:
                ok = ops->persist(context, &proposed);
                break;
            case WRITE_CANDIDATE:
            case WRITE_GOOD: {
                uint8_t slot = record->good_slot ^ (command == WRITE_CANDIDATE);
                if (slot >= COFFEE_USB_OTA_POC_SLOT_COUNT)
                    return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
                ok = ops->write_main_from_slot(context, slot, &record->slots[slot]);
                break;
            }
            case SELECT_CANDIDATE:
            case SELECT_GOOD:
                ok = ops->select_main(context);
                break;
            default:
                return (coffee_usb_ota_poc_recovery_result_t)command;
        }
    }
    return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
}
