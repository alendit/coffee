#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "builtin_protocol.h"
#include "coffee_profile_metrics.h"
#include "control_core.h"
#include "brew_runtime.h"
#include "uart_history.h"
#include <stdlib.h>

typedef void *QueueHandle_t, *QueueSetHandle_t, *SemaphoreHandle_t, *TaskHandle_t, *EventGroupHandle_t;
typedef int portMUX_TYPE;
#include "generated_commands.h"
#include "uart_worker.h"
#define COFFEE_PORT_MASK 3
#define COFFEE_FIRMWARE_REVISION "firmware"
#define COFFEE_TRANSPORT_REVISION "transport"
#define pdTRUE 1
#define portMAX_DELAY 0
#include "client_commands.h"
#include "state.h"

static coffee_uart_state_t coffee_uart;
static coffee_control_core_t core;
#define COFFEE_CONTROL_CORE core
static bool locked, data_available = true;
static bool generated_command_running(void);
static uint32_t cutoff, run;
#ifndef COFFEE_SHOT_REPLAY
static uint32_t resets, revokes, releases;
static coffee_brew_command_result_t reset_result = COFFEE_BREW_RESULT_OK;
#endif
static void state_lock(void) { assert(!locked); locked = true; }
static void state_unlock(void) { assert(locked); locked = false; }
static bool history_locked;
void coffee_history_lock(bool enter) {
    assert(!locked && history_locked != enter);
    history_locked = enter;
}
void *coffee_history_allocate(size_t size) {
    assert(!history_locked && size == 9736);
    return calloc(1, size);
}
void coffee_history_free(void *p) { assert(!history_locked); free(p); }
int32_t coffee_capture_read_pref(const char *space, uint8_t *enabled) {
    assert(!strcmp(space, "coffee_capture") || !strcmp(space, "coffee_flow_dbg"));
    assert(!history_locked);
    *enabled = 0;
    return 0;
}
int32_t coffee_capture_write_pref(const char *space, uint8_t enabled) {
    assert(!strcmp(space, "coffee_capture") || !strcmp(space, "coffee_flow_dbg"));
    assert(!history_locked && enabled <= 1);
    return 0;
}
#ifndef COFFEE_SHOT_REPLAY
static bool data_locked;
void *coffee_capture_allocate(size_t size) {
    assert(!data_locked && !history_locked);
    return calloc(1, size);
}
void coffee_capture_free(void *p) { assert(!data_locked); free(p); }
void coffee_slot_lock(bool enter) {
    assert(!history_locked && data_locked != enter);
    data_locked = enter;
}
uint64_t coffee_slot_clock(void) { assert(data_locked); return 1000; }
bool coffee_capture_send(const coffee_capture_record_t *record, bool *sent, uint32_t *depth) {
    (void)sent;
    (void)depth;
    assert(!data_locked && !history_locked && record->sequence == coffee_uart_capture_cutoff());
    return false;
}
#endif
static void observe_byte(void) {
    const uint8_t byte = 0x80;
    coffee_uart_record(0, COFFEE_ORIGIN_MIRRORED, &byte, 1, 1, 100, 120, 0,
                       true, true, COFFEE_CAPTURE_COMPLETE);
}
static int xSemaphoreTake(void *lock, int delay) { (void)delay; return lock != NULL; }
static void xSemaphoreGive(void *lock) { assert(lock); }
static void vTaskDelay(int ticks) { assert(ticks == 1); }
#ifdef COFFEE_SHOT_REPLAY
extern int64_t esp_timer_get_time(void);
#else
static int64_t esp_timer_get_time(void) { return 1000; }
uint64_t coffee_brew_tick(void) { return (uint64_t)esp_timer_get_time(); }
#endif
static unsigned submissions;
static bool complete_during_submit;
static int xQueueSend(void *queue, const coffee_uart_transfer_t *item, int wait) {
    assert(queue && item->length && !locked && !wait);
    assert(item->direction<2 && queue == coffee_uart.command_queues[item->direction]);
    assert(item->run_generation == 7);
    ++submissions;
    if (complete_during_submit) {
        assert(item->length==4 && !memcmp(item->bytes, "\x80\x11\x02\x03", 4));
        state_lock();
        assert(coffee_command_take(item->direction,item->id));
        assert(!coffee_command_finish(item->direction,item->id,
            COFFEE_FORWARD_COMPLETE,item->length,
            (uint64_t)esp_timer_get_time()+50));
        assert(coffee_command_drain(item->direction)==COFFEE_ISSUE_WAIT);
        state_unlock();
        return pdTRUE;
    }
    return 0; // Simulate a full queue so the owner must unwind its reservation.
}
static unsigned wake_stops;
void coffee_uart_wake_stop(bool fault) {
    assert(!locked && fault && !run);
    ++wake_stops;
}
extern int32_t coffee_flow_restore(void);
#ifdef COFFEE_SHOT_REPLAY
extern void coffee_data_plane_set_identity(const char *, const char *, const char *, const char *);
#else
extern bool coffee_identity_bind_locked(void *, const char *, const char *, const char *, const char *);
static void coffee_data_plane_set_identity(const char *id, const char *profile,
        const char *firmware, const char *transport) {
    assert(id && profile && firmware && transport && !locked);
    assert(!coffee_identity_bind_locked(NULL, id, profile, firmware, transport));
}
#endif
extern bool coffee_identity_matches_locked(const char *);
#ifdef COFFEE_SHOT_REPLAY
bool replay_storage_available(void) {
#else
bool coffee_data_plane_start(void) {
#endif
    // Installing the ID is insufficient to admit a generated command.
    assert(!locked && !generated_command_running());
    return data_available;
}
#ifdef COFFEE_SHOT_REPLAY
extern void coffee_data_plane_pump_strength_startup_notify(void);
extern void coffee_data_plane_release_pump_control(void);
#else
static void coffee_data_plane_pump_strength_startup_notify(void) {}
void coffee_data_plane_release_pump_control(void) { releases++; }
#endif
static bool stop_during_begin;
void coffee_data_plane_stop_input_run_begin(uint32_t generation, uint64_t now,
                                                   uint32_t sequence) {
    assert(now && !locked);
    run = generation;
    cutoff = sequence;
    if (stop_during_begin) {
        stop_during_begin = false;
        state_lock();
        assert(coffee_uart_run_stop_locked(7) == generation);
        state_unlock();
    }
}
void coffee_data_plane_stop_input_run_invalidate(uint32_t generation) {
    if (run == generation) run = 0;
}
#ifndef COFFEE_SHOT_REPLAY
static bool fail_create;
bool coffee_brew_runtime_start(bool *task_create_failed) {
    assert(!locked && !generated_command_running());
    *task_create_failed = fail_create;
    return !fail_create;
}
void coffee_brew_runtime_revoke(const char *id, const char *reason, const char *source) {
    assert((!strcmp(id, "old") || !strcmp(id, "new")) && reason && source);
    assert(!locked);
    if (!strcmp(source, "coffee_uart.mark_worker_fault")) {
        assert(!strcmp(id, "old") && !strcmp(reason, "uart_worker_fault_17"));
    } else {
        assert(!strcmp(reason, "runtime_soft_reset") &&
               !strcmp(source, "coffee_uart.native_soft_reset_cleanup"));
    }
    revokes++;
}
coffee_brew_command_result_t coffee_brew_runtime_command(
        const coffee_brew_command_t *command, uint32_t wait, coffee_brew_status_t *status) {
    assert(command->kind == COFFEE_BREW_CMD_RESET && wait == COFFEE_BREW_COMMAND_WAIT_MS && !status);
    assert(!locked && !generated_command_running());
    resets++;
    return reset_result;
}

#endif
static unsigned retries;
static void xTaskNotifyGive(void *task) {
    assert(!locked && task == coffee_uart.supervisor);
    ++retries;
}
#include "owner.h"
#include "coffee_uart_command_native.inc.h"
#include "coffee_machine_session.inc.h"

enum { COFFEE_SUPERVISOR_STACK_BYTES = 4096, MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2,
       ESP_TASKD_EVENT_PRIO = 20, tskNO_AFFINITY = -1, pdPASS = 1 };
#include "test_uart_boot.h"

// The scheduler defers the owner here. The lease replay runs it synchronously.
int coffee_uart_supervisor_io(uint8_t op, unsigned port, uint32_t ms,
                              const coffee_lifecycle_t *view) {
    (void)op; (void)port; (void)ms; (void)view;
    abort();
}

static const char first[65] = "a", second[65] = "b", profile[65] = "profile", other[65] = "other";
#ifdef COFFEE_SHOT_REPLAY
void replay_client_begin(void) {
#else
static void replay_client_begin(void) {
#endif
    assert(coffee_machine_attach(first, profile) == MACHINE_BOOT_FAILED);
    assert(coffee_machine_detach());
    coffee_machine_boot();
    assert(reserved == COFFEE_PORT_MASK && launches == 1 && coffee_uart.supervisor);
    assert(coffee_uart.control_core == &core && coffee_uart.control_lock);
    coffee_control_core_init(coffee_uart.control_core);
    coffee_uart.published_lifecycle.worker_mask |= 1U << 0;
    coffee_uart.worker_queue_sets[0] = coffee_uart.command_queues[0] = &core;
    coffee_uart.published_lifecycle.state = COFFEE_STATE_RUNNING;
    state_lock();
    for (unsigned i = 1; i <= 6; ++i)
        assert(coffee_uart_run_reset_locked() == i);
    assert(coffee_uart_run_stop_locked(0) == 6);
    state_unlock();
    assert(!coffee_uart_commit_run() && !run && !generated_command_running());
    state_lock();
    assert(coffee_uart_run_reset_locked() == 7);
    state_unlock();
    assert(coffee_uart_commit_run() && !run);
    for (unsigned i = 0; i < 50; ++i) observe_byte();
    assert(coffee_machine_attach(first, other) == MACHINE_PROFILE_MISMATCH);
    data_available = false;
    assert(coffee_machine_attach(first, profile) == MACHINE_START_FAILED && !run);
    assert(!generated_command_running() && !coffee_identity_matches_locked(first));
#ifdef COFFEE_SHOT_REPLAY
    // Retry once with both optional rows present. A failed launch
    // must release the complete reservation and revoke this client.
    assert(coffee_machine_attach(first, profile) == MACHINE_START_FAILED && !run);
    assert(!generated_command_running() && !coffee_identity_matches_locked(first));
#endif
    data_available = true;
    assert(coffee_machine_attach(first, profile) == MACHINE_ATTACHED && cutoff == 50);
    assert(coffee_identity_matches_locked(first));
    assert(!coffee_uart_retry(first, profile));
    coffee_uart.published_lifecycle.state = COFFEE_STATE_FAULT;
    assert(!coffee_uart_retry(second, profile) && !coffee_uart_retry(first, other));
    assert(coffee_uart_retry(first, profile) && retries == 1);
    coffee_uart.published_lifecycle.state = COFFEE_STATE_RUNNING;
}

#ifdef COFFEE_SHOT_REPLAY
int replay_client_handoff(void) {
    coffee_brew_command_t configure = { .kind = COFFEE_BREW_CMD_CONFIGURE };
    configure.config.target_temperature_c = 93.0f;
    coffee_brew_status_t status;
    assert(coffee_brew_runtime_command(&configure, COFFEE_BREW_COMMAND_WAIT_MS, &status)
           == COFFEE_BREW_RESULT_OK);
    assert(status.configured && !status.armed && status.command_id);
    const uint32_t configured = status.command_id;
#else
int main(void) {
    replay_client_begin();
#endif
    observe_byte();
    assert(coffee_machine_attach(first, profile) == MACHINE_ATTACHED && cutoff == 50);
    assert(coffee_machine_attach(second, profile) == MACHINE_PROFILE_MISMATCH);
    coffee_command_receipt_t receipt;
    const uint8_t bytes[] = {0x80, 0x11, 0x02, 0x03};
    uint8_t oversize[65] = {0};
    assert(coffee_command_submit(0, bytes, 0, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_INVALID);
    assert(coffee_command_submit(0, oversize, sizeof(oversize), &receipt, coffee_uart_command_io) == COFFEE_ISSUE_INVALID);
    assert(coffee_command_submit(256, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_INVALID);
    // Queue installation precedes the supervisor granting a lease.
    coffee_uart.worker_queue_sets[1] = coffee_uart.command_queues[1] = &core;
    assert(coffee_command_submit(1, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_NO_WORKER);
    assert(!submissions);
    coffee_uart.published_lifecycle.worker_mask |= 1U << 1;
    // One claimant cannot release another's barrier. A failed operation
    // spanning both directions must leave both counts untouched.
    assert(control_claim_pending_begin(3));
    assert(control_claim_pending_begin(1));
    assert(control_claim_pending_end(3));
    assert(coffee_command_submit(0, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_OWNED);
    assert(coffee_command_submit(1, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_ACCEPTED);
    for (unsigned i = 1; i < UINT8_MAX; ++i) assert(control_claim_pending_begin(1));
    assert(!control_claim_pending_begin(3));
    assert(!control_claim_pending_end(3));
    assert(coffee_command_submit(1, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_ACCEPTED);
    for (unsigned i = 1; i < UINT8_MAX; ++i) assert(control_claim_pending_end(1));
    assert(coffee_command_submit(0, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_OWNED);
    assert(control_claim_pending_end(1));
    assert(!control_claim_pending_end(1));
    assert(coffee_command_submit(0, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_ACCEPTED);
    assert(submissions == 3 && receipt.id && receipt.error == COFFEE_ERR_BUSY);
    assert(generated_commands_settled_locked(3));
    // The global capacity can fill before the other queue receives any
    // work. Rejection there needs a receipt but must not touch the driver.
    uint32_t reservations[COFFEE_ISSUE_LIMIT];
    for (unsigned i = 0; i < COFFEE_ISSUE_LIMIT; ++i) {
        assert(coffee_command_begin(1, 1, 100, true, false, &reservations[i], &receipt)
            == COFFEE_ISSUE_ACCEPTED);
        assert(reservations[i]);
    }
    const uint32_t previous = receipt.id;
    assert(coffee_command_submit(0, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_ACCEPTED);
    assert(receipt.id && receipt.id != previous && receipt.error == COFFEE_ERR_BUSY);
    assert(submissions == 3 && !generated_commands_settled_locked(3) && generated_commands_settled_locked(1));
    coffee_command_receipt_t failed;
    for (unsigned i = 0; i < COFFEE_ISSUE_LIMIT; ++i) {
        coffee_command_submitted(reservations[i], false, &failed);
        assert(failed.error == COFFEE_ERR_BUSY);
    }
    assert(generated_commands_settled_locked(3));
    // A new command preempts an active startup lease. The worker can
    // finish before send returns, but that cannot retire the reservation.
    uint32_t priming=0;
    assert(coffee_control_startup_prime_claim(&core,esp_timer_get_time(),100000,&priming)==COFFEE_CONTROL_OK);
    control_sync_owned_mask();
    assert(priming && coffee_control_owned_mask()==1);
    complete_during_submit=true;
    assert(coffee_command_submit(0,bytes,sizeof(bytes),&receipt,coffee_uart_command_io)==COFFEE_ISSUE_ACCEPTED);
    complete_during_submit=false;
    assert(receipt.id && receipt.state==2 && !receipt.error && receipt.enqueued==sizeof(bytes));
    assert(!coffee_control_authority(&core).prime_held && !coffee_control_owned_mask());
    assert(coffee_command_drain(0)==COFFEE_ISSUE_DONE);
    // A worker can retire the command while the sender is still returning
    // from xQueueSend. Keep the queue alive across the client exchange.
    uint32_t returning;
    assert(coffee_command_begin(0, 1, 100, true, false, &returning, &failed)
        == COFFEE_ISSUE_ACCEPTED);
    assert(coffee_command_take(0, returning));
    assert(!coffee_command_finish(0, returning, COFFEE_FORWARD_COMPLETE, 1, 200));
    assert(coffee_command_drain(0) == COFFEE_ISSUE_WAIT);
    const uint64_t now = esp_timer_get_time();
    static const char old[64] = "old", invalid[64] = "bad/id", next[64] = "new";
    coffee_uart_control_open_input_t open = {
        .session_id = invalid, .runtime_id = first, .profile_revision = profile, .lease_ms = 10000,
#ifdef COFFEE_SHOT_REPLAY
        .service_session = true,
#endif
    };
    coffee_uart_control_open_result_t opened = {0};
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_INVALID_SESSION_ID);
    open.session_id = old;
    open.profile_revision = other;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_IDENTITY);
    open.profile_revision = profile;
    open.lease_ms = 9;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_OPEN_REJECTED);
    assert(!coffee_control_authority(&core).session_active && !coffee_uart.control_ledger.session_id[0]);
    open.lease_ms = 10000;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_OK);
    assert(opened.run_generation == 7 && !strcmp(coffee_uart.control_ledger.session_id, old));
    open.session_id = next;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_OPEN_REJECTED);
    assert(control_session_matches_locked(old) && !strcmp(coffee_uart.control_ledger.session_id, old));
    open.session_id = old;
    coffee_control_plan_t plan = {0};
    plan.enabled[0] = true;
    const coffee_builtin_frame_descriptor_t *frame = coffee_builtin_frame_descriptor(
        COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    coffee_control_descriptor_t *d = &plan.descriptors[0];
    d->length = frame->length;
    d->header = frame->header;
    d->checksum_start = frame->checksum_start;
    d->checksum_end = frame->checksum_end;
    d->checksum_offset = frame->checksum_offset;
    d->checksum_mask = frame->checksum_mask;
    d->hold_us = frame->hold_us;
    memcpy(d->editable_mask, frame->editable_mask, frame->length);
#ifndef COFFEE_SHOT_REPLAY
    assert(coffee_control_publish(&core, "old", &plan, 0, now, NULL) == COFFEE_CONTROL_OK);
#else
    const uint8_t masks[2][64] = {{0, 0, 8}, {0}};
    assert(coffee_control_service_claim(&core, "old", 17, plan.enabled,
        plan.descriptors, masks, now, 500) == COFFEE_CONTROL_OK);
    const coffee_brew_command_t arm = {
        .kind = COFFEE_BREW_CMD_ARM, .owner_id = COFFEE_BREW_OWNER_ID, .session_id = "old",
    };
    const int result = coffee_brew_runtime_command(&arm, COFFEE_BREW_COMMAND_WAIT_MS, &status);
    if (result) fprintf(stderr, "arm result=%d command=%d reason=%s\n", result, status.command_result, status.reason);
    assert(result == COFFEE_BREW_RESULT_OK);
    assert(status.armed && status.command_id != configured);
    assert(coffee_control_direction_enabled(&core, COFFEE_DIR_GICAR_TO_LCC));
    const uint32_t armed = status.command_id;
    const uint32_t epoch = coffee_brew_runtime_epoch();
#endif
    // A detach racing with a replacement session must not erase its ID.
    assert(!coffee_control_detach(&core, &coffee_uart.control_ledger));
    assert(control_session_matches_locked("old"));
#ifndef COFFEE_SHOT_REPLAY
    // A queued preinfusion stop would otherwise edit a future Gicar frame
    // independently of the already closed session.
    assert(coffee_control_preinfusion_stop_request(&core, "shot", 3, 1000)
           == COFFEE_CONTROL_OK);
#endif
    control_sync_owned_mask();
    assert(coffee_command_submit(0, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_OWNED);
    uint8_t original[5] = {d->header, 1, 2, 3, 0};
    original[4] = coffee_protocol_checksum(original, d->checksum_start,
                                            d->checksum_end, d->checksum_mask);
    uint8_t output[5];
    unsigned total = 0;
    for (unsigned i = 0; i < sizeof(original); ++i) {
        if (i == 2) {
            assert(coffee_identity_matches_locked(first));
            assert(!total && coffee_machine_detach());
            assert(!coffee_identity_matches_locked(first));
            assert(!run);
#ifdef COFFEE_SHOT_REPLAY
            coffee_brew_runtime_status(&status);
            coffee_brew_revocation_t revoked;
            coffee_brew_runtime_revocation(&revoked);
            assert(revoked.count == 1 && revoked.epoch == epoch &&
                   !strcmp(revoked.session_id, "old") && !strcmp(revoked.reason, "runtime_soft_reset"));
            assert(coffee_brew_runtime_epoch() == epoch + 1);
            assert(status.command_id != armed && status.command_id &&
                   !status.command_result && !status.configured && !status.armed &&
                   !status.management_busy && !strcmp(status.reason, "awaiting_configuration"));
#else
            assert(revokes == 1 && resets == 1 && releases == 1);
#endif
            assert(!coffee_control_authority(&core).session_active && !control_session_matches_locked("old"));
            assert(!coffee_control_direction_enabled(&core, COFFEE_DIR_GICAR_TO_LCC));
            assert(coffee_control_owned_mask() == 1); // Partial LCC frame only.
            assert(receipt.id);
            coffee_command_read(receipt.id, &receipt);
            assert(receipt.state == 0);
            assert(coffee_command_submit(0, bytes, 1, &receipt, coffee_uart_command_io) == COFFEE_ISSUE_OFFLINE);
            // The new client may attach before the remaining stock bytes arrive.
            assert(coffee_machine_attach(second, profile) == MACHINE_ATTACHED);
            assert(coffee_command_drain(0) == COFFEE_ISSUE_WAIT);
            coffee_command_submitted(returning, true, &failed);
            assert(failed.id == returning && !failed.state);
            assert(coffee_command_drain(0) == COFFEE_ISSUE_DONE);
            assert(coffee_identity_matches_locked(second));
            assert(run == 7 && cutoff == 51 && coffee_control_owned_mask() == 1);
        }
        bool consumed = false;
        while (!consumed) {
            coffee_control_event_t event = {0};
            if (coffee_control_feed_byte(&core, 0, original[i], now + i * 100,
                                         &event, &consumed)) {
                assert(total + event.output_length <= sizeof(output));
                memcpy(output + total, event.output, event.output_length);
                total += event.output_length;
            } else assert(consumed);
        }
    }
    assert(total == sizeof(output) && !memcmp(original, output, total));
    assert(coffee_machine_attach(second, profile) == MACHINE_ATTACHED);
    assert(run == 7 && cutoff == 51 && generated_command_running());
    assert(coffee_control_close(&core, "old") == COFFEE_CONTROL_ERR_SESSION);
    open.service_session = false;
    open.runtime_id = second;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_IDENTITY);
    open.session_id = next;
    open.runtime_id = first;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_IDENTITY);
    open.runtime_id = second;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_OK);
    assert(opened.run_generation == 7 && !strcmp(coffee_uart.control_ledger.session_id, next));
#ifndef COFFEE_SHOT_REPLAY
    // A timed-out reset cannot grant a new client or clear the request
    // ledger. Retry with no brew worker must still release pump authority.
    reset_result = COFFEE_BREW_RESULT_TIMEOUT;
    assert(!coffee_machine_detach());
    assert(!generated_command_running() && !run && releases == 1);
    assert(coffee_machine_attach(first, profile) == MACHINE_PROFILE_MISMATCH);
    assert(!strcmp(coffee_uart.control_ledger.session_id, next));
    reset_result = COFFEE_BREW_RESULT_UNAVAILABLE;
    assert(coffee_machine_detach() && releases == 2 && resets == 3);
    assert(!coffee_uart.control_ledger.session_id[0]);
    fail_create = true;
    assert(coffee_machine_attach(first, profile) == MACHINE_ATTACHED_BREW_CREATE_FAILED);
    assert(generated_command_running() && coffee_identity_matches_locked(first));
    assert(coffee_machine_attach(first, profile) == MACHINE_ATTACHED);
    // Installed workspace survives UART retry. A fault during the stop
    // input publication invalidates that run before workers are released.
    state_lock();
    assert(coffee_uart_run_stop_locked(0) == 7);
    assert(coffee_uart_run_reset_locked() == 8);
    state_unlock();
    stop_during_begin = true;
    assert(coffee_uart_commit_run() && !run && !generated_command_running());
    state_lock();
    assert(coffee_uart_run_fault_locked() == 7);
    assert(coffee_uart_run_reset_locked() == 9);
    state_unlock();
    assert(coffee_uart_commit_run() && run == 9 && generated_command_running());
    open.session_id = old;
    open.runtime_id = first;
    assert(coffee_uart_control_open_native(&open, &opened) == COFFEE_UART_CONTROL_NATIVE_OK);
    assert(opened.run_generation == 9);
    const unsigned before_fault = revokes;
    coffee_uart_stop_workers(17);
    assert(wake_stops == 1 && !run && !generated_command_running());
    assert(!coffee_control_authority(&core).session_active && revokes == before_fault + 1);
#endif
    return 0;
}
