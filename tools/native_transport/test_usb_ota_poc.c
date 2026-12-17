#include "usb_ota_poc.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expression); \
        return 1; \
    } \
} while (0)

static const char kGoodSha[] =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char kGoodRelease[] =
    "1111111111111111111111111111111111111111111111111111111111111111";
static const char kCandidateSha[] =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char kCandidateRelease[] =
    "2222222222222222222222222222222222222222222222222222222222222222";
static const char kWrongRelease[] =
    "3333333333333333333333333333333333333333333333333333333333333333";
static const char kBootNonce[] = "0200000000a1-11290";

typedef struct {
    char events[16];
    size_t event_count;
    int fail_persist_at;
    int persist_calls;
    bool fail_candidate_write;
    bool fail_good_write;
    bool fail_select;
    bool fail_recovery_select;
} witness_t;

static void event(witness_t *witness, char value) {
    if (witness->event_count < sizeof(witness->events)) {
        witness->events[witness->event_count++] = value;
    }
}

static bool persist(void *context,
                    const coffee_usb_ota_poc_record_t *record) {
    witness_t *witness = (witness_t *)context;
    if (!coffee_usb_ota_poc_record_valid(record)) return false;
    ++witness->persist_calls;
    event(witness, 'P');
    return witness->fail_persist_at != witness->persist_calls;
}

static bool write_main(void *context, uint8_t slot,
                       const coffee_usb_ota_poc_slot_t *identity) {
    witness_t *witness = (witness_t *)context;
    if (identity == NULL || identity->size_bytes == 0) return false;
    event(witness, slot == 0 ? '0' : '1');
    if (slot == 0) return !witness->fail_good_write;
    return !witness->fail_candidate_write;
}

static bool select_main(void *context) {
    witness_t *witness = (witness_t *)context;
    event(witness, 'S');
    return !witness->fail_select;
}

static bool select_recovery(void *context) {
    witness_t *witness = (witness_t *)context;
    event(witness, 'R');
    return !witness->fail_recovery_select;
}

static const coffee_usb_ota_poc_recovery_ops_t kOps = {
    .persist = persist,
    .write_main_from_slot = write_main,
    .select_main = select_main,
};

static int make_ready(coffee_usb_ota_poc_record_t *record) {
    coffee_usb_ota_poc_upload_t upload = {0};
    if (!coffee_usb_ota_poc_record_init(record, 4096, kGoodSha,
                                        kGoodRelease) ||
        !coffee_usb_ota_poc_begin_upload(record, 8192, kCandidateSha,
                                         kCandidateRelease, false, &upload) ||
        upload.target_slot != 1 ||
        !coffee_usb_ota_poc_finish_upload(record, &upload, 8192,
                                          kCandidateSha,
                                          kCandidateRelease)) {
        return 0;
    }
    return 1;
}

int main(void) {
    coffee_usb_ota_poc_record_t record = {0}, next = {0};
    witness_t witness = {0};
    CHECK(coffee_usb_ota_poc_record_init(&record, 4096,
                                         kGoodSha, kGoodRelease));
    CHECK(record.state == COFFEE_USB_OTA_POC_GOOD && record.good_slot == 0);
    CHECK(coffee_usb_ota_poc_record_valid(&record));
    CHECK(coffee_usb_ota_poc_runtime_release_matches(
        record.slots[record.good_slot].release_id, kGoodRelease));
    CHECK(!coffee_usb_ota_poc_runtime_release_matches(
        record.slots[record.good_slot].release_id, kBootNonce));

    coffee_usb_ota_poc_record_t corrupt = record;
    corrupt.slots[0].size_bytes++;
    CHECK(!coffee_usb_ota_poc_record_valid(&corrupt));
    CHECK(!coffee_usb_ota_poc_record_init(&next, 0, kGoodSha, kGoodRelease));
    CHECK(!coffee_usb_ota_poc_record_init(&next, 1, "bad", kGoodRelease));

    coffee_usb_ota_poc_record_t exhausted = record;
    exhausted.generation = UINT32_MAX;
    coffee_usb_ota_poc_seal(&exhausted);
    coffee_usb_ota_poc_upload_t exhausted_upload = {0};
    CHECK(!coffee_usb_ota_poc_begin_upload(
        &exhausted, 8192, kCandidateSha, kCandidateRelease, false,
        &exhausted_upload));
    CHECK(exhausted.state == COFFEE_USB_OTA_POC_GOOD &&
          exhausted.slots[0].size_bytes == record.slots[0].size_bytes);

    coffee_usb_ota_poc_upload_t upload = {0};
    CHECK(coffee_usb_ota_poc_begin_upload(
        &record, 8192, kCandidateSha, kCandidateRelease, false, &upload));
    CHECK(upload.target_slot == 1 && record.state == COFFEE_USB_OTA_POC_GOOD);
    CHECK(record.slots[upload.target_slot].size_bytes == 0);
    CHECK(!coffee_usb_ota_poc_finish_upload(
        &record, &upload, 4096, kCandidateSha, kCandidateRelease));
    CHECK(!coffee_usb_ota_poc_finish_upload(
        &record, &upload, 8192, kCandidateSha, kWrongRelease));
    CHECK(coffee_usb_ota_poc_record_valid(&record));
    CHECK(coffee_usb_ota_poc_finish_upload(
        &record, &upload, 8192, kCandidateSha, kCandidateRelease));
    CHECK(record.state == COFFEE_USB_OTA_POC_READY &&
          record.fail_candidate_boot == 0);
    CHECK(coffee_usb_ota_poc_candidate_matches(&record, record.generation, 1,
        8192, kCandidateSha, kCandidateRelease));
    CHECK(!coffee_usb_ota_poc_candidate_matches(&record,
        record.generation - 1U, 1, 8192, kCandidateSha, kCandidateRelease));
    CHECK(!coffee_usb_ota_poc_candidate_matches(&record, record.generation,
        0, 8192, kCandidateSha, kCandidateRelease));
    CHECK(!coffee_usb_ota_poc_candidate_matches(&record, record.generation,
        1, 8191, kCandidateSha, kCandidateRelease));
    CHECK(!coffee_usb_ota_poc_candidate_matches(&record, record.generation,
        1, 8192, kWrongRelease, kCandidateRelease));
    CHECK(!coffee_usb_ota_poc_candidate_matches(&record, record.generation,
        1, 8192, kCandidateSha, kWrongRelease));
    CHECK(coffee_usb_ota_poc_confirm(&record, kCandidateRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_REJECT);
    CHECK(coffee_usb_ota_poc_confirm(&record, kWrongRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_REJECT);
    CHECK(coffee_usb_ota_poc_confirm(&record, kGoodRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_VALID_ONLY);
    CHECK(next.state == COFFEE_USB_OTA_POC_READY && next.good_slot == 0);

    CHECK(coffee_usb_ota_poc_prepare_activation(&record));
    CHECK(coffee_usb_trial_slot(&record, true, kCandidateRelease) == 1);
    CHECK(coffee_usb_trial_slot(&record, false, kCandidateRelease) == -1);
    CHECK(coffee_usb_trial_slot(&record, true, kWrongRelease) == -1);
    CHECK(record.state == COFFEE_USB_OTA_POC_PENDING);
    CHECK(!coffee_usb_ota_poc_candidate_matches(&record, record.generation,
        1, 8192, kCandidateSha, kCandidateRelease));
    CHECK(!coffee_usb_ota_poc_should_hold_candidate_boot(&record, true, true));
    CHECK(!coffee_usb_ota_poc_should_hold_candidate_boot(&record, false, true));
    CHECK(!coffee_usb_ota_poc_should_hold_candidate_boot(&record, true, false));
    CHECK(coffee_usb_ota_poc_confirm(&record, kCandidateRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_PROMOTE);
    CHECK(next.state == COFFEE_USB_OTA_POC_GOOD && next.good_slot == 1 &&
          next.fail_candidate_boot == 0 &&
          strcmp(next.slots[1].release_id, kCandidateRelease) == 0);

    CHECK(make_ready(&record));
    CHECK(coffee_usb_ota_poc_runtime_release_matches(
        kGoodRelease, kGoodRelease));
    CHECK(!coffee_usb_ota_poc_runtime_release_matches(
        kWrongRelease, kGoodRelease));
    CHECK(!coffee_usb_ota_poc_runtime_release_matches(
        kBootNonce, kGoodRelease));
    memset(&witness, 0, sizeof(witness));
    const uint32_t ready_generation = record.generation;
    CHECK(coffee_usb_ota_poc_activate_from_main(
        &record, kGoodRelease, select_recovery, &witness));
    CHECK(record.state == COFFEE_USB_OTA_POC_READY &&
          record.generation == ready_generation &&
          witness.event_count == 1 && witness.events[0] == 'R');
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_REBOOT_MAIN);
    CHECK(record.state == COFFEE_USB_OTA_POC_PENDING &&
          witness.event_count == 4 &&
          memcmp(witness.events, "RP1S", 4) == 0);
    CHECK(coffee_usb_ota_poc_confirm_for_command(
        &record, kCandidateRelease, kCandidateRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_PROMOTE);
    CHECK(coffee_usb_ota_poc_confirm_for_command(
        &record, kWrongRelease, kCandidateRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_REJECT);
    CHECK(coffee_usb_ota_poc_confirm_for_command(
        &record, kBootNonce, kCandidateRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_REJECT);

    CHECK(make_ready(&record));
    memset(&witness, 0, sizeof(witness));
    witness.fail_recovery_select = true;
    const uint32_t failed_selection_generation = record.generation;
    CHECK(!coffee_usb_ota_poc_activate_from_main(
        &record, kGoodRelease, select_recovery, &witness));
    CHECK(record.state == COFFEE_USB_OTA_POC_READY &&
          record.generation == failed_selection_generation &&
          witness.event_count == 1 && witness.events[0] == 'R');
    witness.fail_recovery_select = false;
    witness.event_count = 0;
    CHECK(coffee_usb_ota_poc_activate_from_main(
        &record, kGoodRelease, select_recovery, &witness));
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_REBOOT_MAIN);
    CHECK(witness.event_count == 4 &&
          memcmp(witness.events, "RP1S", 4) == 0);

    CHECK(make_ready(&record));
    upload = (coffee_usb_ota_poc_upload_t){0};
    CHECK(coffee_usb_ota_poc_begin_upload(
        &record, 8192, kCandidateSha, kCandidateRelease, true, &upload));
    CHECK(coffee_usb_ota_poc_finish_upload(
        &record, &upload, 8192, kCandidateSha, kCandidateRelease));
    CHECK(coffee_usb_ota_poc_prepare_activation(&record));
    CHECK(coffee_usb_ota_poc_should_hold_candidate_boot(&record, true, true));
    CHECK(coffee_usb_ota_poc_confirm(&record, kCandidateRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_REJECT);

    CHECK(make_ready(&record));
    memset(&witness, 0, sizeof(witness));
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_REBOOT_MAIN);
    CHECK(witness.event_count == 3 && memcmp(witness.events, "P1S", 3) == 0);
    CHECK(record.state == COFFEE_USB_OTA_POC_PENDING);

    memset(&witness, 0, sizeof(witness));
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_REBOOT_RESTORED);
    CHECK(witness.event_count == 3 && memcmp(witness.events, "P0S", 3) == 0);
    CHECK(record.state == COFFEE_USB_OTA_POC_ROLLBACK);
    CHECK(!coffee_usb_ota_poc_should_hold_candidate_boot(&record, true, true));
    CHECK(coffee_usb_ota_poc_confirm(&record, kCandidateRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_REJECT);
    CHECK(coffee_usb_ota_poc_confirm(&record, kGoodRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_ROLLBACK);
    CHECK(next.state == COFFEE_USB_OTA_POC_GOOD &&
          next.slots[1].size_bytes == 0);

    CHECK(make_ready(&record));
    memset(&witness, 0, sizeof(witness));
    witness.fail_candidate_write = true;
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_REBOOT_RESTORED);
    CHECK(witness.event_count == 5 &&
          memcmp(witness.events, "P1P0S", 5) == 0);
    CHECK(record.state == COFFEE_USB_OTA_POC_ROLLBACK);

    CHECK(make_ready(&record));
    memset(&witness, 0, sizeof(witness));
    witness.fail_select = true;
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_ERROR);
    CHECK(witness.event_count == 6 &&
          memcmp(witness.events, "P1SP0S", 6) == 0);
    CHECK(record.state == COFFEE_USB_OTA_POC_ROLLBACK);

    CHECK(make_ready(&record));
    memset(&witness, 0, sizeof(witness));
    witness.fail_persist_at = 1;
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_ERROR);
    CHECK(witness.event_count == 1 && witness.events[0] == 'P');
    CHECK(record.state == COFFEE_USB_OTA_POC_READY);

    CHECK(make_ready(&record));
    CHECK(coffee_usb_ota_poc_prepare_activation(&record));
    memset(&witness, 0, sizeof(witness));
    witness.fail_persist_at = 1;
    CHECK(coffee_usb_ota_poc_recovery_step(&record, &kOps, &witness) ==
          COFFEE_USB_OTA_POC_RECOVERY_ERROR);
    CHECK(record.state == COFFEE_USB_OTA_POC_PENDING &&
          witness.event_count == 1 && witness.events[0] == 'P');

    CHECK(make_ready(&record));
    CHECK(coffee_usb_ota_poc_prepare_activation(&record));
    CHECK(coffee_usb_ota_poc_confirm(&record, kWrongRelease, &next) ==
          COFFEE_USB_OTA_POC_CONFIRM_REJECT);
    CHECK(record.state == COFFEE_USB_OTA_POC_PENDING);
    puts("usb OTA POC state/recovery witnesses passed");
    return 0;
}
