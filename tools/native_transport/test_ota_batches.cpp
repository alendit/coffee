// Exercise admission and queue refusal through the public update producers.
#include "data_plane.h"
#include "shot_storage.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

uint64_t s_last_uart_activity_us = 0;
uint64_t clock_us = 0;
static coffee_ota_upload_status_t snapshot() {
    coffee_ota_upload_status_t status = {};
    assert(coffee_update_status(nullptr, &status));
    return status;
}
void *s_ota_queue = reinterpret_cast<void *>(1);
int s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

OtaCommand queued = {};
unsigned job_state = 0;
bool fail_enqueue = false;
const char *transaction =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
const char *release_id =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
constexpr uint32_t image_bytes = 1024;
uint64_t now_us() { return clock_us += 100; }
bool early_failure = false;
bool enqueue_ota(OtaCommand *command) {
    if (fail_enqueue) return false;
    command->job_id = 1;
    queued = *command;
    // A higher-priority consumer can finish between queue publication and
    // the sender resuming. Preserve the result of that delivery.
    if (early_failure) coffee_update_state(kOtaStaged, "verification refused");
    job_state = 1;
    return true;
}
// COFFEE_FUNCTIONS

static void reset() {
    coffee_update_reset();
    coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_ABSENT, nullptr);
    const auto digest = transaction;
    fail_enqueue = false;
    assert(coffee_data_plane_ota_upload_begin(transaction, image_bytes, digest, release_id));
    assert(queued.kind == kOtaCommandBegin && snapshot().state == kOtaQueued);
    coffee_update_opened(false);
    job_state = 0;
}

static uint32_t submit() {
    return coffee_data_plane_ota_upload_stream(
        transaction, 0, 12, reinterpret_cast<const uint8_t *>("abc"), 3,
        image_bytes);
}

static bool test_candidate_restore_staged_admission() {
    reset();
    const char *requested =
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
    for (auto state : {kOtaIdle, kOtaStaged, kOtaConfirmed}) {
        coffee_update_state(state, nullptr);
        const auto status = snapshot();
        const auto restore = [&]() {
            return coffee_data_plane_ota_candidate_restore(
                requested, image_bytes, status.sha256, release_id);
        };
        fail_enqueue = true;
        assert(!restore());
        fail_enqueue = false;
        assert(restore() && queued.kind == kOtaCommandCandidateRestore);
        assert(!restore());
        assert(!coffee_data_plane_ota_upload_begin(transaction, image_bytes,
                                                  status.sha256, release_id));
        coffee_update_restored(nullptr);
        assert(snapshot().state == state);
        assert(restore());
        coffee_update_restored(&queued);
        assert(snapshot().state == kOtaStaged && snapshot().received_bytes == image_bytes);
        assert(strcmp(snapshot().transaction_id, requested) == 0);
    }
    for (auto state : {kOtaReceiving, kOtaVerifying, kOtaFailed}) {
        coffee_update_state(state, nullptr);
        assert(!coffee_data_plane_ota_candidate_restore(
            requested, image_bytes, snapshot().sha256, release_id));
    }
    coffee_update_state(kOtaStaged, nullptr);
    coffee_update_usb_stream(true);
    assert(!coffee_data_plane_ota_candidate_restore(
        requested, image_bytes, snapshot().sha256, release_id));
    coffee_update_usb_stream(false);
    return true;
}

static bool test_legacy_admission_is_fenced_by_usb_poc_authority() {
    reset();
    coffee_usb_ota_poc_record_t first = {};
    assert(coffee_usb_ota_poc_record_init(&first, image_bytes, snapshot().sha256, release_id));
    coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &first);
    const char *requested =
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
    if (coffee_data_plane_ota_upload_begin(
            requested, image_bytes, snapshot().sha256, release_id) != 0 ||
        coffee_data_plane_ota_candidate_restore(
            requested, image_bytes, snapshot().sha256, release_id) != 0 ||
        coffee_data_plane_ota_upload_stream(
            transaction, 0, 12, nullptr, 0, 1) != 0 ||
        coffee_data_plane_ota_upload_complete(transaction) != 0 ||
        job_state != 0) return false;
    coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_CORRUPT, nullptr);
    if (coffee_data_plane_ota_candidate_restore(
            requested, image_bytes, snapshot().sha256, release_id) != 0) {
        return false;
    }
    coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_ABSENT, nullptr);
    OtaCommand provision = {};
    provision.kind = kOtaCommandPocProvision;
    provision.machine_off = true;
    provision.size_bytes = image_bytes;
    assert(coffee_update_id(snapshot().sha256, provision.sha256));
    assert(coffee_update_id(release_id, provision.release_id));
    assert(!coffee_receive_reserve(&provision));  // SD writer is active
    coffee_update_state(kOtaIdle, nullptr);
    assert(coffee_receive_reserve(&provision));
    const bool blocked = coffee_data_plane_ota_upload_begin(
        requested, image_bytes, snapshot().sha256, release_id) == 0;
    coffee_receive_refused(&provision);
    return blocked;
}

int main() {
    // A queued health check can reload the preceding journal. A new
    // producer must not race that load, even if its queue send would win.
    coffee_update_reset();
    coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_ABSENT, nullptr);
    fail_enqueue = true;
    assert(!coffee_data_plane_ota_confirm_boot(release_id));
    fail_enqueue = false;
    assert(coffee_data_plane_ota_confirm_boot(release_id));
    assert(!coffee_data_plane_ota_upload_begin(transaction, image_bytes, transaction, release_id));
    assert(!coffee_data_plane_ota_confirm_boot(release_id));
    reset();
    assert(!coffee_data_plane_ota_confirm_boot(release_id));
    assert(submit());
    assert(!submit());
    assert(!coffee_update_usb_stream(false));
    assert(!coffee_update_usb_stream(true));
    reset();
    fail_enqueue = true;
    assert(!submit() && !coffee_update_streaming());
    reset();
    assert(!coffee_data_plane_ota_upload_stream(transaction, 1, 12, nullptr, 0, 1));
    assert(!coffee_data_plane_ota_upload_stream(transaction, 0, 12, nullptr, 0,
                                                image_bytes + 1));
    assert(!coffee_data_plane_ota_upload_stream(transaction, 0, 12, nullptr, 1, 1));
    coffee_update_opened(true);
    clock_us = 29'999'899;
    assert(!coffee_data_plane_ota_activate(transaction, true));
    assert(!coffee_data_plane_ota_activate(transaction, false));
    fail_enqueue = true;
    assert(!coffee_data_plane_ota_activate(transaction, true));
    assert(snapshot().state == kOtaStaged);
    fail_enqueue = false;
    early_failure = true;
    assert(coffee_data_plane_ota_activate(transaction, true));
    assert(snapshot().state == kOtaStaged);
    assert(strcmp(snapshot().error, "verification refused") == 0);
    assert(strcmp(queued.release_id, release_id) == 0);
    early_failure = false;
    assert(coffee_data_plane_ota_activate(transaction, true));
    assert(snapshot().state == kOtaActivating);
    assert(!coffee_data_plane_ota_activate(transaction, true));
    assert(coffee_update_current(&queued));
    coffee_ota_record_t previous = {};
    assert(coffee_ota_record_init(&previous, release_id, transaction, release_id,
                                  image_bytes, queued.sha256));
    coffee_update_journal(&previous, true);
    assert(snapshot().state == kOtaActivating);
    assert(coffee_update_current(&queued));
    coffee_update_present(release_id);
    assert(coffee_update_waiting(transaction, 59, 60));
    assert(!coffee_update_waiting(transaction, 60, 60));
    coffee_update_present(transaction);
    assert(!coffee_update_waiting(transaction, 0, 60));
    assert(test_candidate_restore_staged_admission());
    assert(test_legacy_admission_is_fenced_by_usb_poc_authority());
    puts("PASS OTA admission and queue handoff");
}
