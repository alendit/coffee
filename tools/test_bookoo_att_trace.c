#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "bookoo_scale_att_trace.h"

static coffee_scale_att_trace_t trace;
static coffee_scale_att_trace_record_t records[
    COFFEE_SCALE_ATT_TRACE_CAPACITY];

typedef struct {
    const uint8_t *segments[3];
    size_t segment_lengths[3];
    size_t segment_count;
    bool fail;
    size_t copied;
} byte_chain_t;

static int copy_chain(void *context, size_t length, uint8_t *destination) {
    byte_chain_t *chain = context;
    size_t remaining = length;
    size_t offset = 0;
    if (chain->fail) return -1;
    for (size_t index = 0; index < chain->segment_count && remaining != 0;
         index++) {
        size_t amount = chain->segment_lengths[index];
        if (amount > remaining) amount = remaining;
        memcpy(destination + offset, chain->segments[index], amount);
        offset += amount;
        remaining -= amount;
    }
    chain->copied = offset;
    return remaining == 0 ? 0 : -1;
}

static void reset_trace(uint16_t capacity) {
    memset(records, 0, sizeof(records));
    coffee_scale_att_trace_init(&trace);
    assert(coffee_scale_att_trace_set_storage(&trace, records, capacity));
}

static void arm_and_connect(uint32_t capture_id, uint16_t handle,
                            uint32_t generation) {
    assert(coffee_scale_att_trace_arm(&trace, capture_id, 100, 45000));
    assert(coffee_scale_att_trace_connected(&trace, handle, generation, 101));
}

static void test_storage_refusal_and_arm_bounds(void) {
    coffee_scale_att_trace_t unavailable;
    coffee_scale_att_trace_init(&unavailable);
    assert(!coffee_scale_att_trace_arm(&unavailable, 1, 0, 1));
    assert(unavailable.state == COFFEE_SCALE_ATT_TRACE_EMPTY);

    reset_trace(COFFEE_SCALE_ATT_TRACE_CAPACITY);
    assert(!coffee_scale_att_trace_arm(&trace, 1, 0, 0));
    assert(!coffee_scale_att_trace_arm(
        &trace, 1, 0, COFFEE_SCALE_ATT_TRACE_MAX_DURATION_MS + 1U));
    assert(!coffee_scale_att_trace_set_storage(
        &trace, records, COFFEE_SCALE_ATT_TRACE_CAPACITY + 1U));
    arm_and_connect(1, 0x22, 5);
}

static void test_connection_birth_precedes_public_gap_confirmation(void) {
    const uint8_t request[] = {0x10, 0x01, 0x00, 0xff, 0xff, 0x00, 0x28};
    byte_chain_t chain = {
        .segments = {request}, .segment_lengths = {sizeof(request)},
        .segment_count = 1,
    };
    reset_trace(4);
    assert(coffee_scale_att_trace_arm(&trace, 40, 100, 45000));
    assert(coffee_scale_att_trace_bind_birth(&trace, 0x77, 30, 101));
    assert(trace.state == COFFEE_SCALE_ATT_TRACE_CAPTURING);
    assert(trace.connection_handle == 0x77);
    assert(trace.connection_generation == 30);
    assert(trace.connection_birth_at_us == 101);
    assert(trace.connection_birth_seen);
    assert(trace.connected_at_us == 0);

    uint64_t cookie = coffee_scale_att_trace_begin_packet(&trace, 102,
        COFFEE_SCALE_ATT_TRACE_RX, 0x77, 30, 4, sizeof(request),
        copy_chain, &chain);
    assert(cookie != 0);
    assert(coffee_scale_att_trace_finish_packet(&trace, cookie, 8));
    assert(trace.record_count == 1);
    assert(records[0].time_us == 102);
    assert(records[0].connection_handle == 0x77);
    assert(records[0].connection_generation == 30);
    assert(records[0].cid == 4);
    assert(records[0].direction == COFFEE_SCALE_ATT_TRACE_RX);
    assert(records[0].result == 8);
    assert(records[0].captured_length == sizeof(request));
    assert(memcmp(records[0].pdu, request, sizeof(request)) == 0);

    assert(coffee_scale_att_trace_connected(&trace, 0x77, 30, 500));
    assert(trace.connection_birth_at_us == 101);
    assert(trace.connected_at_us == 500);
    assert(!coffee_scale_att_trace_connected(&trace, 0x78, 30, 501));
    assert(!coffee_scale_att_trace_connected(&trace, 0x77, 31, 502));
    assert(trace.connection_handle == 0x77);
    assert(trace.connection_generation == 30);
    assert(trace.connection_birth_at_us == 101);
    assert(trace.connected_at_us == 500);

    coffee_scale_att_trace_snapshot_t snapshot = {0};
    coffee_scale_att_trace_snapshot(&trace, &snapshot);
    assert(snapshot.connection_birth_at_us == 101);
    assert(snapshot.connection_birth_seen);
    assert(snapshot.connected_at_us == 500);

    reset_trace(4);
    assert(coffee_scale_att_trace_arm(&trace, 41, 600, 45000));
    assert(coffee_scale_att_trace_connected(&trace, 0x79, 32, 601));
    assert(trace.connection_birth_at_us == 0);
    assert(!trace.connection_birth_seen);
    assert(trace.connected_at_us == 601);
}

static void test_chained_max_pdu_result_and_detached_page(void) {
    uint8_t bytes[COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES];
    for (size_t index = 0; index < sizeof(bytes); index++) {
        bytes[index] = (uint8_t)((index * 17U + 3U) & 0xffU);
    }
    byte_chain_t chain = {
        .segments = {bytes, bytes + 127, bytes + 327},
        .segment_lengths = {127, 200, 200},
        .segment_count = 3,
    };
    reset_trace(4);
    arm_and_connect(2, 0x22, 6);
    uint64_t cookie = coffee_scale_att_trace_begin_packet(
        &trace, 1234, COFFEE_SCALE_ATT_TRACE_RX, 0x22, 6, 4,
        sizeof(bytes), copy_chain, &chain);
    assert(cookie != 0);
    assert(chain.copied == sizeof(bytes));
    assert(records[0].time_us == 1234);
    assert(records[0].direction == COFFEE_SCALE_ATT_TRACE_RX);
    assert(records[0].connection_handle == 0x22);
    assert(records[0].connection_generation == 6);
    assert(records[0].cid == 4);
    assert(records[0].pdu_length == sizeof(bytes));
    assert(records[0].captured_length == sizeof(bytes));
    assert(memcmp(records[0].pdu, bytes, sizeof(bytes)) == 0);
    assert(records[0].result == COFFEE_SCALE_ATT_TRACE_PENDING_RESULT);

    coffee_scale_att_trace_record_t page[COFFEE_SCALE_ATT_TRACE_PAGE_RECORDS];
    memset(page, 0, sizeof(page));
    uint32_t next = 0;
    assert(coffee_scale_att_trace_copy_page(
        &trace, 2, 0, page, COFFEE_SCALE_ATT_TRACE_PAGE_RECORDS, &next) == 0);
    assert(next == 0);

    assert(coffee_scale_att_trace_finish_packet(&trace, cookie, -7));
    assert(!coffee_scale_att_trace_finish_packet(&trace, cookie, 0));
    assert(records[0].result == -7);
    assert((records[0].flags & COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING) == 0);

    assert(coffee_scale_att_trace_copy_page(
        &trace, 2, 0, page, COFFEE_SCALE_ATT_TRACE_PAGE_RECORDS, &next) == 1);
    assert(next == 1);
    assert(page[0].captured_length == COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES);
    assert(memcmp(page[0].pdu, bytes, sizeof(bytes)) == 0);
    assert(!coffee_scale_att_trace_page_complete(&trace, next));
    assert(coffee_scale_att_trace_stop(&trace, 1235));
    assert(coffee_scale_att_trace_page_complete(&trace, next));
    page[0].pdu[0] ^= 0xffU;
    assert(records[0].pdu[0] == bytes[0]);
    assert(coffee_scale_att_trace_copy_page(
        &trace, 1, 0, page, 1, &next) == 0);
}

static void test_truncation_counted_once_and_copy_failure(void) {
    uint8_t bytes[COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES];
    memset(bytes, 0xa5, sizeof(bytes));
    byte_chain_t chain = {
        .segments = {bytes}, .segment_lengths = {sizeof(bytes)},
        .segment_count = 1,
    };
    reset_trace(4);
    arm_and_connect(3, 0x23, 7);
    uint64_t cookie = coffee_scale_att_trace_begin_packet(
        &trace, 200, COFFEE_SCALE_ATT_TRACE_TX, 0x23, 7, 4,
        70000, copy_chain, &chain);
    assert(cookie != 0);
    assert(records[0].pdu_length == 70000U);
    assert(records[0].captured_length == COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES);
    assert((records[0].flags & COFFEE_SCALE_ATT_TRACE_FLAG_TRUNCATED) != 0);
    assert(trace.truncated_packets == 1);
    assert(coffee_scale_att_trace_finish_packet(&trace, cookie, 0));

    chain.fail = true;
    cookie = coffee_scale_att_trace_begin_packet(
        &trace, 201, COFFEE_SCALE_ATT_TRACE_RX, 0x23, 7, 4,
        8, copy_chain, &chain);
    assert(cookie != 0);
    assert(records[1].pdu_length == 8);
    assert(records[1].captured_length == 0);
    assert((records[1].flags & COFFEE_SCALE_ATT_TRACE_FLAG_COPY_FAILED) != 0);
    assert(trace.copy_failures == 1);
    assert(coffee_scale_att_trace_finish_packet(&trace, cookie, -8));
    assert(records[1].result == -8);
}

static void test_packet_admission_enforces_deadline_without_timer(void) {
    uint8_t byte = 0x5c;
    byte_chain_t chain = {
        .segments = {&byte}, .segment_lengths = {1}, .segment_count = 1,
    };
    reset_trace(4);
    assert(coffee_scale_att_trace_arm(&trace, 32, 1000, 1));
    assert(coffee_scale_att_trace_connected(&trace, 0x32, 9, 1001));

    uint64_t cookie = coffee_scale_att_trace_begin_packet(
        &trace, 1999, COFFEE_SCALE_ATT_TRACE_RX, 0x32, 9, 4,
        1, copy_chain, &chain);
    assert(cookie != 0);
    assert(chain.copied == 1);
    assert(trace.record_count == 1);
    assert(coffee_scale_att_trace_finish_packet(&trace, cookie, 0));

    chain.copied = 0;
    assert(coffee_scale_att_trace_begin_packet(
        &trace, 2000, COFFEE_SCALE_ATT_TRACE_RX, 0x32, 9, 4,
        1, copy_chain, &chain) == 0);
    assert(trace.state == COFFEE_SCALE_ATT_TRACE_EXPIRED);
    assert(trace.stopped_at_us == 2000);
    assert(trace.record_count == 1);
    assert(chain.copied == 0);
    assert(trace.dropped_packets == 0);
    assert(trace.truncated_packets == 0);
    assert(trace.copy_failures == 0);

    assert(coffee_scale_att_trace_begin_packet(
        &trace, 2001, COFFEE_SCALE_ATT_TRACE_TX, 0x32, 9, 4,
        1, copy_chain, &chain) == 0);
    assert(trace.record_count == 1);
    assert(chain.copied == 0);
}

static void test_reserved_copy_is_hidden_and_fences_rearm(void) {
    reset_trace(1);
    arm_and_connect(30, 0x31, 8);
    uint8_t *destination = NULL;
    uint16_t copy_length = 0;
    uint64_t cookie = coffee_scale_att_trace_reserve_packet(
        &trace, 400, COFFEE_SCALE_ATT_TRACE_RX, 0x31, 8, 4,
        COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES, &destination, &copy_length);
    assert(cookie != 0);
    assert(destination == records[0].pdu);
    assert(copy_length == COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES);
    assert(trace.state == COFFEE_SCALE_ATT_TRACE_FULL);
    assert(trace.writers == 1);
    assert((records[0].flags & COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING) != 0);

    coffee_scale_att_trace_record_t page[1];
    uint32_t next = 0;
    assert(coffee_scale_att_trace_copy_page(&trace, 30, 0, page, 1, &next) == 0);
    assert(next == 0);
    assert(!coffee_scale_att_trace_arm(&trace, 31, 401, 1000));

    for (size_t index = 0; index < copy_length; index++) {
        destination[index] = (uint8_t)(index ^ 0x5aU);
    }
    assert(coffee_scale_att_trace_complete_copy(&trace, cookie, true));
    assert(trace.writers == 0);
    assert((records[0].flags & COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING) == 0);
    assert(coffee_scale_att_trace_copy_page(&trace, 30, 0, page, 1, &next) == 0);
    assert(next == 0);
    assert((records[0].flags & COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING) != 0);
    assert(coffee_scale_att_trace_finish_packet(&trace, cookie, -4));
    assert(coffee_scale_att_trace_copy_page(&trace, 30, 0, page, 1, &next) == 1);
    assert(next == 1);
    assert(page[0].pdu[0] == 0x5aU);
    assert(page[0].pdu[copy_length - 1U] ==
           (uint8_t)((copy_length - 1U) ^ 0x5aU));
}

static void test_oldest_preserved_full_freeze_and_timeout_metadata(void) {
    uint8_t byte = 0;
    byte_chain_t chain = {
        .segments = {&byte}, .segment_lengths = {1}, .segment_count = 1,
    };
    reset_trace(COFFEE_SCALE_ATT_TRACE_CAPACITY);
    arm_and_connect(4, 0x44, 11);
    uint64_t final_cookie = 0;
    for (uint32_t index = 0; index < COFFEE_SCALE_ATT_TRACE_CAPACITY; index++) {
        byte = (uint8_t)index;
        uint64_t cookie = coffee_scale_att_trace_begin_packet(
            &trace, 1000 + index, COFFEE_SCALE_ATT_TRACE_TX,
            0x44, 11, 4, 1, copy_chain, &chain);
        assert(cookie != 0);
        if (index + 1U == COFFEE_SCALE_ATT_TRACE_CAPACITY) {
            final_cookie = cookie;
        } else {
            assert(coffee_scale_att_trace_finish_packet(&trace, cookie,
                                                        (int32_t)index));
        }
    }
    assert(trace.state == COFFEE_SCALE_ATT_TRACE_FULL);
    assert(trace.record_count == COFFEE_SCALE_ATT_TRACE_CAPACITY);
    uint32_t next = COFFEE_SCALE_ATT_TRACE_CAPACITY - 1U;
    coffee_scale_att_trace_record_t last_page[1];
    assert(coffee_scale_att_trace_copy_page(&trace, 4, next, last_page, 1,
                                             &next) == 0);
    assert(next == COFFEE_SCALE_ATT_TRACE_CAPACITY - 1U);
    assert(!coffee_scale_att_trace_page_complete(&trace, next));
    assert(!coffee_scale_att_trace_stop(&trace, 2000));
    byte = 0xee;
    assert(coffee_scale_att_trace_begin_packet(
        &trace, 2001, COFFEE_SCALE_ATT_TRACE_RX, 0x44, 11, 4,
        1, copy_chain, &chain) == 0);
    assert(trace.dropped_packets == 1);
    assert(records[0].pdu[0] == 0);
    assert(records[COFFEE_SCALE_ATT_TRACE_CAPACITY - 1U].pdu[0] == 0xff);

    assert(coffee_scale_att_trace_record_gattc_timeout(
        &trace, 3000, 0x44, 4, 0x0c, 11, -7, 0x13, 0));
    assert(trace.gattc_timeout_seen);
    assert(trace.gattc_timeout_handle == 0x44);
    assert(trace.gattc_timeout_generation == 11);
    assert(trace.gattc_timeout_cid == 4);
    assert(trace.gattc_timeout_opcode == 0x0c);
    assert(trace.gattc_timeout_status == -7);
    assert(trace.gattc_timeout_reason == 0x13);
    assert(trace.terminate_result == 0);
    assert(coffee_scale_att_trace_finish_packet(&trace, final_cookie, 0));
    assert(records[COFFEE_SCALE_ATT_TRACE_CAPACITY - 1U].result == 0);
    assert(coffee_scale_att_trace_copy_page(
        &trace, 4, next, last_page, 1, &next) == 1);
    assert(next == COFFEE_SCALE_ATT_TRACE_CAPACITY);
    assert(coffee_scale_att_trace_page_complete(&trace, next));
}

static void test_idle_expiry_and_disconnect_freeze(void) {
    uint64_t deadline = 0;
    reset_trace(4);
    assert(coffee_scale_att_trace_arm(&trace, 5, 0, 1));
    assert(coffee_scale_att_trace_next_deadline(&trace, &deadline));
    assert(deadline == 1000);
    assert(!coffee_scale_att_trace_expire(&trace, 999));
    assert(coffee_scale_att_trace_expire(&trace, 1000));
    assert(trace.state == COFFEE_SCALE_ATT_TRACE_EXPIRED);
    assert(trace.stopped_at_us == 1000);
    assert(!coffee_scale_att_trace_next_deadline(&trace, &deadline));
    assert(!coffee_scale_att_trace_connected(&trace, 0x55, 12, 1001));

    reset_trace(4);
    arm_and_connect(6, 0x55, 12);
    uint8_t byte = 0x84;
    byte_chain_t chain = {
        .segments = {&byte}, .segment_lengths = {1}, .segment_count = 1,
    };
    uint64_t cookie = coffee_scale_att_trace_begin_packet(
        &trace, 201, COFFEE_SCALE_ATT_TRACE_RX, 0x55, 12, 4,
        1, copy_chain, &chain);
    assert(cookie != 0);
    assert(coffee_scale_att_trace_disconnected(&trace, 202,
                                               0x55, 12, 0x213));
    assert(trace.state == COFFEE_SCALE_ATT_TRACE_DISCONNECTED);
    assert(trace.disconnect_status == 0x213);
    assert(coffee_scale_att_trace_begin_packet(
        &trace, 203, COFFEE_SCALE_ATT_TRACE_RX, 0x55, 12, 4,
        1, copy_chain, &chain) == 0);
    assert(coffee_scale_att_trace_finish_packet(&trace, cookie, -12));
    assert(records[0].result == -12);
    assert(!coffee_scale_att_trace_finish_packet(&trace, cookie, 0));
    assert(trace.stale_completions == 1);
    assert(!coffee_scale_att_trace_disconnected(&trace, 204,
                                                0x55, 13, 0x214));
    assert(!coffee_scale_att_trace_record_gattc_timeout(
        &trace, 205, 0x55, 4, 0x0c, 12, -7, 0x13, 0));
}

static void test_rearm_stale_completion_and_handle_reuse(void) {
    uint8_t byte = 0x11;
    byte_chain_t chain = {
        .segments = {&byte}, .segment_lengths = {1}, .segment_count = 1,
    };
    reset_trace(4);
    arm_and_connect(7, 0x66, 20);
    uint64_t old_cookie = coffee_scale_att_trace_begin_packet(
        &trace, 300, COFFEE_SCALE_ATT_TRACE_TX, 0x66, 20, 4,
        1, copy_chain, &chain);
    assert(old_cookie != 0);
    assert(coffee_scale_att_trace_stop(&trace, 301));
    assert(coffee_scale_att_trace_arm(&trace, 8, 302, 45000));
    assert(coffee_scale_att_trace_connected(&trace, 0x66, 21, 303));

    assert(!coffee_scale_att_trace_finish_packet(&trace, old_cookie, -99));
    assert(trace.stale_completions == 1);
    assert(trace.record_count == 0);
    assert(coffee_scale_att_trace_begin_packet(
        &trace, 304, COFFEE_SCALE_ATT_TRACE_RX, 0x66, 20, 4,
        1, copy_chain, &chain) == 0);
    assert(!coffee_scale_att_trace_record_gattc_timeout(
        &trace, 305, 0x66, 4, 0x0c, 20, -7, 0x13, 0));

    byte = 0x22;
    uint64_t new_cookie = coffee_scale_att_trace_begin_packet(
        &trace, 306, COFFEE_SCALE_ATT_TRACE_RX, 0x66, 21, 4,
        1, copy_chain, &chain);
    assert(new_cookie != 0);
    assert(new_cookie != old_cookie);
    assert(records[0].connection_generation == 21);
    assert(records[0].pdu[0] == 0x22);
    assert(coffee_scale_att_trace_finish_packet(&trace, new_cookie, 0));

    assert(!coffee_scale_att_trace_arm(&trace, 8, 307, 45000));
}

int main(void) {
    test_storage_refusal_and_arm_bounds();
    test_connection_birth_precedes_public_gap_confirmation();
    test_chained_max_pdu_result_and_detached_page();
    test_truncation_counted_once_and_copy_failure();
    test_packet_admission_enforces_deadline_without_timer();
    test_reserved_copy_is_hidden_and_fences_rearm();
    test_oldest_preserved_full_freeze_and_timeout_metadata();
    test_idle_expiry_and_disconnect_freeze();
    test_rearm_stale_completion_and_handle_reuse();
    return 0;
}
