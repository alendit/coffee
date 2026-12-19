#include "bookoo_scale_timer.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static coffee_bookoo_timer_event_t event(uint8_t phase,
        const char *shot_id, uint32_t epoch, uint64_t shot_start_us,
        uint64_t phase_at_us) {
    coffee_bookoo_timer_event_t result = { 0 };
    result.phase = phase;
    result.lifecycle_epoch = epoch;
    result.shot_start_us = shot_start_us;
    result.phase_boundary_us = phase_at_us;
    result.phase_at_us = phase_at_us;
    snprintf(result.shot_id, sizeof(result.shot_id), "%s", shot_id);
    return result;
}

static void assert_payload(uint8_t command, const uint8_t expected[6]) {
    uint8_t actual[6] = { 0 };
    assert(coffee_bookoo_timer_command_payload(command, actual));
    assert(memcmp(actual, expected, sizeof(actual)) == 0);
    assert((uint8_t)(actual[0] ^ actual[1] ^ actual[2] ^ actual[3] ^
                     actual[4] ^ actual[5]) == 0);
}

static void test_payloads(void) {
    const uint8_t reset[6] = {0x03, 0x0A, 0x06, 0x00, 0x00, 0x0F};
    const uint8_t start[6] = {0x03, 0x0A, 0x04, 0x00, 0x00, 0x0D};
    const uint8_t stop[6] = {0x03, 0x0A, 0x05, 0x00, 0x00, 0x0C};
    assert_payload(COFFEE_BOOKOO_TIMER_COMMAND_RESET, reset);
    assert_payload(COFFEE_BOOKOO_TIMER_COMMAND_START, start);
    assert_payload(COFFEE_BOOKOO_TIMER_COMMAND_STOP, stop);
    uint8_t invalid[6];
    assert(!coffee_bookoo_timer_command_payload(
        COFFEE_BOOKOO_TIMER_COMMAND_NONE, invalid));
}

static void test_phase_observer(void) {
    coffee_bookoo_timer_phase_observer_t observer = { 0 };
    coffee_bookoo_timer_event_t emitted = { 0 };
    assert(!coffee_bookoo_timer_phase_observe(&observer, "shot-a", 4, true,
        true, 1500, 1000, false, 0, false, 0, false, 0, false, &emitted));
    assert(observer.provisional_seen);
    assert(coffee_bookoo_timer_phase_observe(&observer, "shot-a", 4, true,
        false, 2000, 1000, false, 0, false, 0, false, 0, false, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
           (emitted.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0 &&
           emitted.phase_at_us == 2000 && emitted.phase_boundary_us == 1000 &&
           emitted.shot_start_us == 1000);
    assert(!coffee_bookoo_timer_phase_observe(&observer, "shot-a", 4, true,
        false, 2100, 1000, false, 0, false, 0, false, 0, false, &emitted));
    assert(coffee_bookoo_timer_phase_observe(&observer, "shot-a", 4, false,
        false, 6500, 1000, false, 0, false, 0, true, 6500, false, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
           emitted.phase_at_us == 6500 && emitted.phase_boundary_us == 6500);
    assert(!coffee_bookoo_timer_phase_observe(&observer, "shot-a", 4, false,
        false, 6600, 1000, false, 0, false, 0, true, 6500, false, &emitted));

    memset(&observer, 0, sizeof(observer));
    assert(!coffee_bookoo_timer_phase_observe(&observer, "bloom-shot", 8,
        true, true, 10000, 10000, true, 0, false, 0, false, 0, false, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_NONE);
    assert(coffee_bookoo_timer_phase_observe(&observer, "bloom-shot", 8,
        true, false, 15000, 10000, true, 0, true, 9999, false, 0, false, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
           (emitted.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) == 0 &&
           emitted.phase_boundary_us == 10000);
    assert(coffee_bookoo_timer_phase_observe(&observer, "bloom-shot", 8,
        true, false, 20000, 10000, true, 0, true, 20000, false, 0, false, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_START &&
           emitted.phase_at_us == 20000 && emitted.phase_boundary_us == 20000);
    assert(coffee_bookoo_timer_phase_observe(&observer, "bloom-shot", 8,
        false, false, 24000, 10000, true, 0, true, 20000, true, 24000, false, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
           emitted.phase_at_us == 24000);

    memset(&observer, 0, sizeof(observer));
    assert(!coffee_bookoo_timer_phase_observe(&observer, "failed-shot", 9,
        true, false, 30000, 30000, true, 1, false, 0, false, 0, false, &emitted));
    assert(!observer.started);

    memset(&observer, 0, sizeof(observer));
    assert(!coffee_bookoo_timer_phase_observe(&observer, "midshot-join", 9,
        true, false, 35000, 30000, true, 0, true, 32000, false, 0, false, &emitted));
    assert(!observer.reset_sent && !observer.started);

    memset(&observer, 0, sizeof(observer));
    assert(!coffee_bookoo_timer_phase_observe(&observer, "short-shot", 10,
        true, true, 40000, 40000, false, 0, false, 0, false, 0, false, &emitted));
    assert(!coffee_bookoo_timer_phase_observe(&observer, "short-shot", 10,
        false, true, 50000, 40000, false, 0, false, 0, true, 50000, false, &emitted));
    assert(observer.ended && !observer.reset_sent && !observer.started &&
           emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_NONE);
}

static void test_event_queue(void) {
    coffee_bookoo_timer_event_queue_t queue = { 0 };
    coffee_bookoo_timer_event_t input = event(
        COFFEE_BOOKOO_TIMER_PHASE_START, "queued-shot", 2, 100, 100);
    coffee_bookoo_timer_event_t output = { 0 };
    coffee_bookoo_timer_event_queue_init(&queue);
    for (size_t i = 0; i < COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY; ++i)
        assert(coffee_bookoo_timer_event_queue_push(&queue, &input));
    assert(!coffee_bookoo_timer_event_queue_push(&queue, &input));
    assert(queue.dropped == 1);
    for (size_t i = 0; i < COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY; ++i) {
        assert(coffee_bookoo_timer_event_queue_pop(&queue, &output));
        assert(output.phase == input.phase &&
               strcmp(output.shot_id, input.shot_id) == 0);
    }
    assert(!coffee_bookoo_timer_event_queue_pop(&queue, &output));
}

static void test_qualified_native_start_without_provisional_shot(void) {
    coffee_bookoo_timer_phase_observer_t observer = { 0 };
    coffee_bookoo_timer_event_t emitted = { 0 };
    // The native owner creates the recorder shot after cleaning qualification.
    assert(coffee_bookoo_timer_phase_observe(&observer, "native-shot", 11,
        true, false, 50000, 50000, false, 0, false, 0, false, 0,
        true, &emitted));
    assert(!observer.provisional_seen && observer.started &&
        emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
        (emitted.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0 &&
        emitted.phase_boundary_us == 50000);
    assert(!coffee_bookoo_timer_phase_observe(&observer, "native-shot", 11,
        true, false, 51000, 50000, false, 0, false, 0, false, 0,
        true, &emitted));
    assert(coffee_bookoo_timer_phase_observe(&observer, "native-shot", 11,
        false, false, 60000, 50000, false, 0, false, 0, true, 60000,
        false, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_END);

    memset(&observer, 0, sizeof(observer));
    assert(coffee_bookoo_timer_phase_observe(&observer, "native-bloom", 12,
        true, false, 70000, 70000, true, 0, false, 0, false, 0,
        true, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
        (emitted.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) == 0);
    assert(!coffee_bookoo_timer_phase_observe(&observer, "native-bloom", 12,
        true, false, 75000, 70000, true, 0, false, 0, false, 0,
        true, &emitted));
    assert(coffee_bookoo_timer_phase_observe(&observer, "native-bloom", 12,
        true, false, 80000, 70000, true, 0, true, 80000, false, 0,
        true, &emitted));
    assert(emitted.phase == COFFEE_BOOKOO_TIMER_PHASE_START &&
        emitted.phase_boundary_us == 80000);
}

static void test_reset_ack_gates_start_and_end_cancels_it(void) {
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    coffee_bookoo_timer_owner_t owner = { 0 };
    coffee_bookoo_timer_event_t shot_start = event(
        COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "ordered-shot", 3, 1000, 1200);
    coffee_bookoo_timer_event_t start = event(
        COFFEE_BOOKOO_TIMER_PHASE_START, "ordered-shot", 3, 1000, 1800);
    coffee_bookoo_timer_event_t end = event(
        COFFEE_BOOKOO_TIMER_PHASE_END, "ordered-shot", 3, 1000, 3000);
    shot_start.phase_boundary_us = 1000;
    coffee_bookoo_timer_owner_init(&owner);
    assert(coffee_bookoo_timer_begin(&owner, &shot_start, 900, 7, 1,
        address, 2000, 5000000));
    assert(coffee_bookoo_timer_start(&owner, &start));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_RESET);
    assert(coffee_bookoo_timer_mark_submitted(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 2100, 5000000));
    assert(coffee_bookoo_timer_end(&owner, &end, 2150, 5000000));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_NONE);
    assert(coffee_bookoo_timer_complete(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 0, 2200));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_NONE);
    assert(owner.status.state == COFFEE_BOOKOO_TIMER_STATE_COMPLETE &&
           owner.status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED);
}

static void test_reset_waits_for_bloom_then_start_is_queued(void) {
    const uint8_t address[6] = {1, 3, 5, 7, 9, 11};
    coffee_bookoo_timer_owner_t owner = { 0 };
    coffee_bookoo_timer_event_t shot_start = event(
        COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "bloom-owner", 5, 1000, 2000);
    coffee_bookoo_timer_event_t start = event(
        COFFEE_BOOKOO_TIMER_PHASE_START, "bloom-owner", 5, 1000, 3000);
    shot_start.phase_boundary_us = 1000;
    coffee_bookoo_timer_owner_init(&owner);
    assert(coffee_bookoo_timer_begin(&owner, &shot_start, 900, 12, 1,
        address, 2000, 5000000));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_RESET);
    assert(coffee_bookoo_timer_mark_submitted(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 2100, 5000000));
    assert(coffee_bookoo_timer_complete(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 0, 2200));
    assert(owner.status.state == COFFEE_BOOKOO_TIMER_STATE_WAITING_FOR_START &&
           owner.status.start_state ==
               COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED &&
           coffee_bookoo_timer_next_command(&owner) ==
               COFFEE_BOOKOO_TIMER_COMMAND_NONE);
    assert(coffee_bookoo_timer_start(&owner, &start));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_START);
}

static void test_bloom_event_before_reset_ack_is_gated(void) {
    const uint8_t address[6] = {2, 4, 6, 8, 10, 12};
    coffee_bookoo_timer_owner_t owner = { 0 };
    coffee_bookoo_timer_event_t shot_start = event(
        COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "early-bloom", 6, 1000, 2000);
    coffee_bookoo_timer_event_t start = event(
        COFFEE_BOOKOO_TIMER_PHASE_START, "early-bloom", 6, 1000, 2000);
    shot_start.phase_boundary_us = 1000;
    start.phase_boundary_us = 1500;
    coffee_bookoo_timer_owner_init(&owner);
    assert(coffee_bookoo_timer_begin(&owner, &shot_start, 900, 13, 1,
        address, 2000, 5000000));
    assert(coffee_bookoo_timer_mark_submitted(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 2100, 5000000));
    assert(coffee_bookoo_timer_start(&owner, &start));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_NONE);
    assert(coffee_bookoo_timer_complete(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 0, 2200));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_START);
}

static void test_reset_unknown_does_not_release_start(void) {
    const uint8_t address[6] = {3, 5, 7, 9, 11, 13};
    coffee_bookoo_timer_owner_t owner = { 0 };
    coffee_bookoo_timer_event_t shot_start = event(
        COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "unknown-reset", 7, 1000, 2000);
    coffee_bookoo_timer_event_t start = event(
        COFFEE_BOOKOO_TIMER_PHASE_START, "unknown-reset", 7, 1000, 2500);
    shot_start.phase_boundary_us = 1000;
    coffee_bookoo_timer_owner_init(&owner);
    assert(coffee_bookoo_timer_begin(&owner, &shot_start, 900, 14, 1,
        address, 2000, 5000000));
    assert(coffee_bookoo_timer_start(&owner, &start));
    assert(coffee_bookoo_timer_mark_submitted(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 2100, 5000000));
    assert(coffee_bookoo_timer_complete(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, -1, 2200));
    assert(owner.status.state == COFFEE_BOOKOO_TIMER_STATE_UNKNOWN &&
           owner.status.reset_state == COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN &&
           owner.status.start_state ==
               COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED &&
           !coffee_bookoo_timer_is_active(&owner) &&
           coffee_bookoo_timer_next_command(&owner) ==
               COFFEE_BOOKOO_TIMER_COMMAND_NONE);
    assert(!coffee_bookoo_timer_start(&owner, &start));
}

static void test_start_unknown_then_same_link_stop(void) {
    const uint8_t address[6] = {6, 5, 4, 3, 2, 1};
    const uint8_t other_address[6] = {6, 5, 4, 3, 2, 0};
    coffee_bookoo_timer_owner_t owner = { 0 };
    coffee_bookoo_timer_event_t shot_start = event(
        COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "shot-b", 12, 1000, 1200);
    coffee_bookoo_timer_event_t start = event(
        COFFEE_BOOKOO_TIMER_PHASE_START, "shot-b", 12, 1000, 1500);
    coffee_bookoo_timer_event_t end = event(
        COFFEE_BOOKOO_TIMER_PHASE_END, "shot-b", 12, 1000, 4000);
    coffee_bookoo_timer_owner_init(&owner);
    shot_start.phase_boundary_us = 1000;
    assert(coffee_bookoo_timer_begin(&owner, &shot_start, 900, 9, 0,
        address, 1500, 5000000));
    assert(coffee_bookoo_timer_link_matches(&owner, 9, 0, address));
    assert(!coffee_bookoo_timer_link_matches(&owner, 10, 0, address));
    assert(!coffee_bookoo_timer_link_matches(&owner, 9, 0, other_address));
    assert(coffee_bookoo_timer_start(&owner, &start));
    assert(coffee_bookoo_timer_mark_submitted(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 1600, 5000000));
    assert(coffee_bookoo_timer_complete(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 0, 1700));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_START);
    assert(coffee_bookoo_timer_mark_submitted(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_START, 1800, 5000000));
    assert(coffee_bookoo_timer_complete(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_START, -1, 1900));
    assert(owner.status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN &&
           coffee_bookoo_timer_is_active(&owner));
    assert(coffee_bookoo_timer_end(&owner, &end, 4000, 5000000));
    assert(coffee_bookoo_timer_next_command(&owner) ==
           COFFEE_BOOKOO_TIMER_COMMAND_STOP);
    assert(coffee_bookoo_timer_mark_submitted(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_STOP, 4100, 5000000));
    assert(coffee_bookoo_timer_complete(&owner,
        COFFEE_BOOKOO_TIMER_COMMAND_STOP, 0, 4200));
    assert(owner.status.state == COFFEE_BOOKOO_TIMER_STATE_COMPLETE &&
           owner.status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN &&
           owner.status.stop_state ==
               COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE);
    assert(!coffee_bookoo_timer_is_active(&owner));
}

static void test_late_join_stale_end_and_timeout(void) {
    const uint8_t address[6] = {9, 8, 7, 6, 5, 4};
    coffee_bookoo_timer_owner_t owner = { 0 };
    coffee_bookoo_timer_event_t shot_start = event(
        COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "late-shot", 21, 1000, 1200);
    coffee_bookoo_timer_event_t start = event(
        COFFEE_BOOKOO_TIMER_PHASE_START, "late-shot", 21, 1000, 1500);
    coffee_bookoo_timer_event_t stale_end = event(
        COFFEE_BOOKOO_TIMER_PHASE_END, "other-shot", 21, 1000, 3000);
    shot_start.phase_boundary_us = 1000;
    coffee_bookoo_timer_owner_init(&owner);
    assert(!coffee_bookoo_timer_begin(&owner, &shot_start, 1800, 3, 0,
        address, 1900, 5000000));
    assert(owner.status.state == COFFEE_BOOKOO_TIMER_STATE_SKIPPED &&
           owner.status.reason == COFFEE_BOOKOO_TIMER_REASON_LATE_CONNECTION);
    assert(coffee_bookoo_timer_begin(&owner, &shot_start, 900, 3, 0,
        address, 1500, 5000000));
    assert(!coffee_bookoo_timer_end(&owner, &stale_end, 2000, 5000000));
    assert(coffee_bookoo_timer_expire(&owner, 5001500));
    assert(owner.status.state == COFFEE_BOOKOO_TIMER_STATE_ERROR &&
           owner.status.reset_state == COFFEE_BOOKOO_TIMER_COMMAND_ERROR &&
           coffee_bookoo_timer_next_command(&owner) ==
               COFFEE_BOOKOO_TIMER_COMMAND_NONE);

    coffee_bookoo_timer_owner_t disconnected = { 0 };
    coffee_bookoo_timer_owner_init(&disconnected);
    assert(coffee_bookoo_timer_begin(&disconnected, &shot_start, 900, 3, 0,
        address, 1500, 5000000));
    assert(coffee_bookoo_timer_mark_submitted(&disconnected,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 1600, 5000000));
    assert(coffee_bookoo_timer_complete(&disconnected,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 0, 1700));
    assert(coffee_bookoo_timer_start(&disconnected, &start));
    assert(coffee_bookoo_timer_mark_submitted(&disconnected,
        COFFEE_BOOKOO_TIMER_COMMAND_START, 1800, 5000000));
    coffee_bookoo_timer_connection_lost(&disconnected, 3, -7);
    assert(disconnected.status.state == COFFEE_BOOKOO_TIMER_STATE_UNKNOWN &&
           disconnected.status.start_state ==
               COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN &&
           !coffee_bookoo_timer_is_active(&disconnected) &&
           coffee_bookoo_timer_next_command(&disconnected) ==
               COFFEE_BOOKOO_TIMER_COMMAND_NONE);
    assert(!coffee_bookoo_timer_begin(&disconnected, &shot_start, 1800, 4, 0,
        address, 1900, 5000000));
    assert(disconnected.status.reason ==
           COFFEE_BOOKOO_TIMER_REASON_LATE_CONNECTION);
}

static void test_manager_handoff(void) {
    assert(coffee_timer_deadline_us() == UINT64_MAX);
    coffee_timer_link_t link = {
        .ready_us = 10, .generation = 7, .address_type = 1,
        .address = {1, 2, 3, 4, 5, 6}, .ready = true,
    };
    coffee_bookoo_timer_event_t shot = event(
        COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "timer", 9, 20, 20);
    shot.flags = COFFEE_BOOKOO_TIMER_EVENT_START_READY;
    assert(coffee_timer_admit(&shot, true, 20, 1000, -1));
    assert(coffee_timer_drain(&link, 20, 1000));
    assert(!coffee_timer_drain(&link, 20, 1000));
    uint8_t bytes[6] = {0};
    // An outstanding tare delays reset. A completion on a replaced link
    // must not unlock a queued start for this generation.
    assert(!coffee_timer_prepare(&link, true, 21, 1000, -1, bytes));
    assert(coffee_timer_prepare(&link, false, 22, 1000, -1, bytes)
        == COFFEE_BOOKOO_TIMER_COMMAND_RESET && bytes[2] == 6);
    assert(coffee_timer_write_pending());
    coffee_timer_connection_lost(8, -1);
    assert(!coffee_timer_expire(23));
    assert(!coffee_timer_receipt(8, 1, link.address, 0, 0, 23));
    assert(!coffee_timer_prepare(&link, false, 24, 1000, -1, bytes));
    assert(coffee_timer_receipt(7, 1, link.address, 0, 0, 25));
    assert(coffee_timer_prepare(&link, false, 26, 1000, -1, bytes)
        == COFFEE_BOOKOO_TIMER_COMMAND_START && bytes[2] == 4);
    assert(coffee_timer_receipt(7, 1, link.address, 0, 0, 27));
    for (unsigned i = 0; i < COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY; ++i)
        assert(coffee_timer_admit(&shot, true, 28, 1000, -1));
    coffee_bookoo_timer_event_t end = event(
        COFFEE_BOOKOO_TIMER_PHASE_END, "timer", 9, 20, 29);
    assert(coffee_timer_admit(&end, true, 29, 1000, -1));
    assert(!coffee_timer_drain(&link, 29, 1000));
    const uint8_t stop = coffee_timer_prepare(&link, false, 30, 1000, -1, bytes);
    assert(stop == COFFEE_BOOKOO_TIMER_COMMAND_STOP && bytes[2] == 5);
    assert(coffee_timer_receipt(7, 0, NULL, stop, -17, 31));
    coffee_bookoo_timer_status_t status = {0};
    assert(coffee_timer_snapshot(&status) == 1);
    assert(status.transport_status == -17 && !coffee_timer_write_pending());

    shot = event(COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, "next", 10, 40, 40);
    assert(coffee_timer_admit(&shot, true, 40, 1000, -1));
    assert(coffee_timer_drain(&link, 40, 1000));
    assert(coffee_timer_prepare(&link, false, 41, 1000, -1, bytes)
        == COFFEE_BOOKOO_TIMER_COMMAND_RESET);
    assert(coffee_timer_deadline_us() == 1041);
    assert(!coffee_timer_expire(1040));
    assert(coffee_timer_expire(1041));
    assert(!coffee_timer_expire(1042));
    assert(!coffee_timer_receipt(7, 1, link.address, 0, 0, 1043));
    assert(coffee_timer_snapshot(&status) == 1);
    assert(status.state == COFFEE_BOOKOO_TIMER_STATE_UNKNOWN);
    assert(status.reason == COFFEE_BOOKOO_TIMER_REASON_WRITE_TIMEOUT);
    assert(coffee_timer_deadline_us() == UINT64_MAX);
}

int main(void) {
    test_manager_handoff();
    test_qualified_native_start_without_provisional_shot();
    test_payloads();
    test_phase_observer();
    test_event_queue();
    test_reset_ack_gates_start_and_end_cancels_it();
    test_reset_waits_for_bloom_then_start_is_queued();
    test_bloom_event_before_reset_ack_is_gated();
    test_reset_unknown_does_not_release_start();
    test_start_unknown_then_same_link_stop();
    test_late_join_stale_end_and_timeout();
    puts("bookoo scale timer owner witness passed");
    return 0;
}
