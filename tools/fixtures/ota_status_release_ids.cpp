#include "data_plane.h"
#include "coffee_text.h"
#include "ota_journal.h"
#include "update_commands.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef const char *mp_obj_t;
#define mp_const_none NULL
#define mp_obj_new_dict(size) "dict"
#define mp_obj_new_int(value) "integer"
#define mp_obj_new_int_from_uint(value) "integer"
#define mp_obj_new_int_from_ull(value) "integer"
#define MP_ERROR_TEXT(text) (text)
#define mp_raise_msg(type, message) \
    do { (void)(type); (void)(message); abort(); } while (0)
#define dict_store(object, key, value) store(#key, value)
#define ESP_LOGE(tag, format, ...) ((void)(tag), (void)(format))
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

static int s_lock;
static coffee_ota_record_t journal_record;
static coffee_ota_record_t written_record;
static coffee_usb_ota_poc_lookup_t s_usb_ota_poc_status_lookup =
    COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
static bool saw_current;
static bool saw_previous;
static bool saw_journal_write;
static char written_path[96];
static const char kStorageLogTag[] = "test";

static int mp_type_KeyError;

bool coffee_ota_journal_load_detailed(
        const char *, const char *, coffee_ota_journal_slots_t *workspace,
        coffee_ota_journal_load_result_t *result) {
    workspace->slots[1] = journal_record;
    result->selected_slot = 1U;
    return true;
}

bool coffee_ota_journal_write(const char *path,
                              const coffee_ota_record_t *record) {
    snprintf(written_path, sizeof(written_path), "%s", path);
    written_record = *record;
    saw_journal_write = true;
    return true;
}

coffee_usb_ota_poc_lookup_t usb_ota_poc_lookup_snapshot() {
    return s_usb_ota_poc_status_lookup;
}

bool dual_slot_ota_status(const char *, coffee_ota_upload_status_t *) {
    assert(false);
    return false;
}

static void coffee_uart_copy_ota_id(mp_obj_t id, char *out) {
    snprintf(out, COFFEE_OTA_ID_BYTES, "%s", id);
}

static mp_obj_t mp_obj_new_str(const char *text, size_t length) {
    assert(strlen(text) == length);
    return text;
}

static const char *ota_upload_state_name(uint8_t) { return "confirmed"; }

static void store(const char *key, mp_obj_t value) {
    if (strcmp(key, "MP_QSTR_release_id") == 0) {
        if (journal_record.candidate_release_id[0])
            assert(value && strcmp(value, journal_record.candidate_release_id) == 0);
        else
            assert(value == mp_const_none);
        saw_current = true;
    } else if (strcmp(key, "MP_QSTR_previous_release_id") == 0) {
        if (journal_record.previous_release_id[0])
            assert(value && strcmp(value, journal_record.previous_release_id) == 0);
        else
            assert(value == mp_const_none);
        saw_previous = true;
    }
}

#include "ota_journal_state.inc"
#include "ota_status.inc"

static void set_journal_ids(char previous_byte) {
    char candidate[65] = {}, previous[65] = {};
    memset(candidate, 'a', 64);
    memset(previous, previous_byte, 64);
    assert(coffee_ota_record_init(&journal_record, candidate, previous,
                                  candidate, 1024, candidate));
    journal_record.backup_bytes = 900;
    memcpy(journal_record.backup_sha256, previous, sizeof(previous));
    journal_record.phase = COFFEE_OTA_PHASE_MAIN_CONFIRMED;
    coffee_ota_record_seal(&journal_record);
    assert(coffee_ota_record_valid(&journal_record));
}

static void assert_status_ids(void) {
    saw_current = false;
    saw_previous = false;
    coffee_uart_ota_status(mp_const_none);
    assert(saw_current && saw_previous);
}

int main(void) {
    StorageJournal journal = {};
    assert_status_ids();
    set_journal_ids('b');
    assert(load_ota_record(journal));
    assert_status_ids();

    // A changed predecessor is invalid until resealed. The bad write
    // must not change the workspace's last confirmed identity.
    journal_record.previous_release_id[0] = 'c';
    assert(!persist_ota_record(&journal, &journal_record));
    assert(!saw_journal_write);
    journal_record.previous_release_id[0] = 'b';
    assert_status_ids();

    set_journal_ids('c');
    assert(journal.slot == 1U);
    saw_journal_write = false;
    assert(persist_ota_record(&journal, &journal_record));
    assert(saw_journal_write && strcmp(written_path,
        "/sd/coffee-ota/journal.0") == 0);
    assert(strcmp(written_record.previous_release_id, journal_record.previous_release_id) == 0);
    assert_status_ids();
    journal_record = written_record;
    assert(load_ota_record(journal));
    assert_status_ids();
    return 0;
}
