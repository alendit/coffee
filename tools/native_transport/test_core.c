#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "transport_core.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

typedef struct {
    uint8_t output[256];
    size_t output_length;
    int writes[16];
    size_t writes_length;
    size_t write_index;
    unsigned write_calls;
    unsigned pauses;
    size_t abort_after_output;
    bool deny_target_lock;
    bool target_locked;
    unsigned finish_calls;
    bool finish_saw_lock;
} fake_writer_t;

static int fake_write(void *context, const uint8_t *bytes, size_t length) {
    fake_writer_t *writer = context;
    writer->write_calls++;
    int requested = writer->write_index < writer->writes_length ?
        writer->writes[writer->write_index++] : (int)length;
    if (requested < 0) {
        return requested;
    }
    size_t count = (size_t)requested;
    if (count > length) {
        count = length;
    }
    if (count != 0) {
        memcpy(writer->output + writer->output_length, bytes, count);
        writer->output_length += count;
    }
    return requested;
}

static bool fake_abort(void *context) {
    fake_writer_t *writer = context;
    return writer->abort_after_output != 0 &&
        writer->output_length >= writer->abort_after_output;
}

static void fake_pause(void *context) {
    fake_writer_t *writer = context;
    writer->pauses++;
}

static bool fake_target_lock(void *context, uint32_t wait_steps) {
    fake_writer_t *writer = context;
    (void)wait_steps;
    if (writer->deny_target_lock) {
        return false;
    }
    writer->target_locked = true;
    return true;
}

static void fake_target_unlock(void *context) {
    fake_writer_t *writer = context;
    writer->target_locked = false;
}

static void fake_finish(void *context, coffee_forward_result_t result,
                        size_t enqueued) {
    fake_writer_t *writer = context;
    writer->finish_calls++;
    writer->finish_saw_lock = writer->target_locked &&
        result == COFFEE_FORWARD_COMPLETE && enqueued != 0;
}

static int test_partial_forwarding(void) {
    const uint8_t input[] = {0x00, 0x3f, 0x80, 0xff, 0x21, 0x00};
    fake_writer_t writer = {
        .writes = {0, 1, 0, 2, 3},
        .writes_length = 5,
    };
    size_t enqueued = 0;
    coffee_forward_result_t result = coffee_forward_chunk(
        input, sizeof(input), 3, fake_write, fake_abort, fake_pause,
        &writer, &enqueued);
    CHECK(result == COFFEE_FORWARD_COMPLETE);
    CHECK(enqueued == sizeof(input));
    CHECK(writer.output_length == sizeof(input));
    CHECK(memcmp(writer.output, input, sizeof(input)) == 0);
    CHECK(writer.pauses == 2);
    return 0;
}

static int test_capture_full_does_not_hold_forwarding(void) {
    const uint8_t input[] = {0x3f, 0x03, 0x10, 0x80};
    coffee_capture_ring_t ring = {0};
    coffee_capture_record_t record = {0};
    fake_writer_t writer = {0};
    size_t enqueued = 0;

    for (unsigned i = 1; i <= COFFEE_CAPTURE_RING_CAPACITY; ++i) {
        record.sequence = i;
        CHECK(coffee_capture_ring_push(&ring, &record));
    }
    CHECK(ring.count == COFFEE_CAPTURE_RING_CAPACITY);

    coffee_forward_result_t result = coffee_forward_chunk(
        input, sizeof(input), 2, fake_write, fake_abort, fake_pause,
        &writer, &enqueued);
    CHECK(result == COFFEE_FORWARD_COMPLETE);
    CHECK(enqueued == sizeof(input));
    CHECK(writer.output_length == sizeof(input));
    CHECK(memcmp(writer.output, input, sizeof(input)) == 0);

    record.sequence = COFFEE_CAPTURE_RING_CAPACITY + 1;
    record.length = sizeof(input);
    CHECK(!coffee_capture_ring_push(&ring, &record));
    CHECK(ring.count == COFFEE_CAPTURE_RING_CAPACITY);
    CHECK(ring.dropped == 1);
    return 0;
}

static int test_capture_jsonl_preserves_origin_and_timestamps(void) {
    coffee_capture_record_t record = {
        .sequence = 71,
        .direction = COFFEE_DIR_GICAR_TO_LCC,
        .origin = COFFEE_ORIGIN_GENERATED,
        .flags = COFFEE_CAPTURE_PARTIAL,
        .length = 2,
        .tx_fifo_enqueued = 1,
        .rx_read_us = 123456,
        .tx_fifo_enqueued_us = 123499,
        .timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_TX_ENQUEUE,
        .bytes = {0x00, 0xa5},
    };
    char line[896];
    size_t length = coffee_capture_record_jsonl(
        &record, "runtime-01", "profile-02", "firmware-03", "transport-04",
        line, sizeof(line));
    CHECK(length > 0 && length < sizeof(line));
    CHECK(strstr(line, "\"elapsed_us\":123456") != NULL);
    CHECK(strstr(line, "\"source\":\"gicar\"") != NULL);
    CHECK(strstr(line, "\"hex\":\"00a5\"") != NULL);
    CHECK(strstr(line, "\"sequence\":71") != NULL);
    CHECK(strstr(line, "\"direction\":\"gicar_to_lcc\"") != NULL);
    CHECK(strstr(line, "\"origin\":\"generated\"") != NULL);
    CHECK(strstr(line, "\"flags\":1") != NULL);
    CHECK(strstr(line, "\"rx_read_us\":123456") != NULL);
    CHECK(strstr(line, "\"timing_scope\":\"chunk\"") != NULL);
    CHECK(strstr(line, "\"tx_fifo_enqueued_us\":123499") != NULL);
    CHECK(strstr(line, "\"runtime_id\":\"runtime-01\"") != NULL);
    CHECK(strstr(line, "\"profile_revision\":\"profile-02\"") != NULL);
    CHECK(strstr(line, "\"firmware_revision\":\"firmware-03\"") != NULL);
    CHECK(strstr(line, "\"transport_revision\":\"transport-04\"") != NULL);
    CHECK(strstr(line, "\"capture_schema_revision\":3}\n") != NULL);
    CHECK(strstr(line, "\"frame_ready_us\":null") != NULL);
    CHECK(strstr(line, "\"rule_processed_us\":null") != NULL);
    CHECK(strstr(line, "\"tx_lock_wait_us\":null") != NULL);

    record.rx_read_us = 0;
    record.timing_flags &= (uint8_t)~COFFEE_TIMING_RX;
    length = coffee_capture_record_jsonl(
        &record, "runtime-01", "profile-02", "firmware-03", "transport-04",
        line, sizeof(line));
    CHECK(length > 0 && strstr(line, "\"elapsed_us\":123499") != NULL);
    CHECK(strstr(line, "\"rx_read_us\":null") != NULL);
    record.length = COFFEE_TRANSPORT_CHUNK_BYTES + 1;
    CHECK(coffee_capture_record_jsonl(
        &record, "runtime-01", "profile-02", "firmware-03", "transport-04",
        line, sizeof(line)) == 0);
    return 0;
}

static int test_control_capture_links_original_and_applied_views(void) {
    coffee_capture_record_t record = {
        .sequence = 17,
        .direction = COFFEE_DIR_LCC_TO_GICAR,
        .origin = COFFEE_ORIGIN_CONTROL,
        .flags = COFFEE_CAPTURE_COMPLETE,
        .length = 5,
        .tx_fifo_enqueued = 5,
        .rx_read_us = 1000,
        .tx_fifo_enqueued_us = 1400,
        .frame_ready_us = 1200,
        .rule_processed_us = 1250,
        .tx_lock_wait_us = 25,
        .timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_FRAME_READY |
            COFFEE_TIMING_RULE_PROCESSED | COFFEE_TIMING_TX_LOCK_WAIT |
            COFFEE_TIMING_TX_ENQUEUE,
        .bytes = {0x80, 0, 0x0f, 0, 0x0f},
        .record_type = 1,
        .control_action = 1,
        .output_length = 5,
        .output_bytes = {0x80, 0, 0x07, 0, 0x07},
        .frame_id = 9,
        .control_generation = 4,
        .control_rule_id = 5,
        .control_session_id = "session-a",
        .control_owner_count = 2,
        .control_owner_ids = {3, 4},
    };
    char line[2048];
    size_t length = coffee_capture_record_jsonl(
        &record, "runtime-01", "profile-02", "firmware-03", "transport-04",
        line, sizeof(line));
    CHECK(length != 0 && length < sizeof(line));
    CHECK(strstr(line, "\"record_type\":\"control_frame\"") != NULL);
    CHECK(strstr(line, "\"timing_scope\":\"frame\"") != NULL);
    CHECK(strstr(line, "\"action\":\"patch\"") != NULL);
    CHECK(strstr(line, "\"frame_id\":9") != NULL);
    CHECK(strstr(line, "\"generation\":4") != NULL);
    CHECK(strstr(line, "\"rule_id\":5") != NULL);
    CHECK(strstr(line, "\"owner_ids\":[3,4]") != NULL);
    CHECK(strstr(line, "\"frame_ready_us\":1200") != NULL);
    CHECK(strstr(line, "\"rule_processed_us\":1250") != NULL);
    CHECK(strstr(line, "\"tx_lock_wait_us\":25") != NULL);
    CHECK(strstr(line, "\"ingress\":{\"hex\":\"80000f000f\"") != NULL);
    CHECK(strstr(line, "\"egress\":{\"dropped\":false,\"hex\":\"8000070007\"") != NULL);
    CHECK(strstr(line, "\"tx_fifo_enqueued\":5") != NULL);

    record.control_action = 3;
    record.output_length = 0;
    length = coffee_capture_record_jsonl(
        &record, "runtime-01", "profile-02", "firmware-03", "transport-04",
        line, sizeof(line));
    CHECK(length != 0);
    CHECK(strstr(line, "\"action\":\"drop\"") != NULL);
    CHECK(strstr(line, "\"egress\":{\"dropped\":true,\"hex\":null") != NULL);
    return 0;
}

static int test_machine_event_ring_has_independent_cursors_and_explicit_gaps(void) {
    coffee_machine_event_ring_t ring = {0};
    coffee_machine_event_t event = {0};
    event.kind = COFFEE_MACHINE_EVENT_FRAME;
    event.direction = COFFEE_DIR_GICAR_TO_LCC;
    event.length = 2;
    event.output_length = 2;
    event.original[0] = 0x81;
    event.original[1] = 0x08;
    event.output[0] = 0x81;
    event.output[1] = 0x00;
    event.frame_id = 91;
    CHECK(coffee_machine_event_ring_push(&ring, &event));
    event.frame_id = 92;
    CHECK(coffee_machine_event_ring_push(&ring, &event));
    event.frame_id = 93;
    CHECK(coffee_machine_event_ring_push(&ring, &event));

    coffee_machine_event_batch_t first = {0};
    coffee_machine_event_batch_t second = {0};
    CHECK(coffee_machine_event_ring_read(&ring, 0, 2, &first));
    CHECK(first.count == 2 && first.records[0].frame_id == 91 &&
          first.records[1].frame_id == 92);
    CHECK(coffee_machine_event_ring_read(&ring, 0, 3, &second));
    CHECK(second.count == 3 && second.records[0].frame_id == 91 &&
          second.records[2].frame_id == 93);
    CHECK(second.records[0].original[1] == 0x08 &&
          second.records[0].output[1] == 0x00);

    for (unsigned i = 0; i < COFFEE_MACHINE_EVENT_CAPACITY; i++) {
        event.frame_id = 100U + i;
        event.original[1] = (uint8_t)i;
        CHECK(coffee_machine_event_ring_push(&ring, &event));
    }
    coffee_machine_event_batch_t overflow = {0};
    CHECK(coffee_machine_event_ring_read(&ring, 0, 16, &overflow));
    CHECK(overflow.newest_sequence == 35 && overflow.lost == 3 &&
          overflow.count == 16 && overflow.records[0].sequence == 4);
    CHECK(coffee_machine_event_ring_read(&ring, 34, 16, &first));
    CHECK(first.count == 1 && first.records[0].sequence == 35 &&
          first.records[0].frame_id == 131);
    return 0;
}

static int test_forward_errors_are_bounded_and_report_prefix(void) {
    const uint8_t input[] = {1, 2, 3, 4, 5};
    fake_writer_t stopped = {
        .writes = {2}, .writes_length = 1, .abort_after_output = 2,
    };
    size_t enqueued = 0;
    coffee_forward_result_t result = coffee_forward_chunk(
        input, sizeof(input), 4, fake_write, fake_abort, fake_pause,
        &stopped, &enqueued);
    CHECK(result == COFFEE_FORWARD_CANCELLED);
    CHECK(enqueued == 2);
    CHECK(stopped.output_length == 2);

    fake_writer_t io_error = {.writes = {2, -1}, .writes_length = 2};
    result = coffee_forward_chunk(input, sizeof(input), 4, fake_write,
                                  fake_abort, fake_pause, &io_error, &enqueued);
    CHECK(result == COFFEE_FORWARD_IO_ERROR);
    CHECK(enqueued == 2);

    fake_writer_t stalled = {.writes = {0, 0, 0}, .writes_length = 3};
    result = coffee_forward_chunk(input, sizeof(input), 2, fake_write,
                                  fake_abort, fake_pause, &stalled, &enqueued);
    CHECK(result == COFFEE_FORWARD_STALLED);
    CHECK(enqueued == 0);
    CHECK(stalled.write_calls == 3);
    CHECK(stalled.pauses == 2);
    return 0;
}

static int test_generated_egress_validation(void) {
    uint8_t payload[COFFEE_TRANSPORT_CHUNK_BYTES + 1] = {0x3f, 0x00, 0xff};
    CHECK(coffee_validate_egress_bytes(COFFEE_DIR_LCC_TO_GICAR,
                                       payload, 1));
    CHECK(coffee_validate_egress_bytes(COFFEE_DIR_GICAR_TO_LCC,
                                       payload, sizeof(payload) - 1));
    CHECK(!coffee_validate_egress_bytes((coffee_direction_t)2, payload, 1));
    CHECK(!coffee_validate_egress_bytes(COFFEE_DIR_LCC_TO_GICAR,
                                        NULL, 1));
    CHECK(!coffee_validate_egress_bytes(COFFEE_DIR_LCC_TO_GICAR,
                                        payload, 0));
    CHECK(!coffee_validate_egress_bytes(COFFEE_DIR_LCC_TO_GICAR,
                                        payload, sizeof(payload)));
    coffee_capture_ring_t ring = {0};
    coffee_capture_record_t record = {.origin = COFFEE_ORIGIN_MIRRORED};
    coffee_capture_record_t drained = {0};
    CHECK(coffee_capture_ring_push(&ring, &record));
    record.origin = COFFEE_ORIGIN_GENERATED;
    CHECK(coffee_capture_ring_push(&ring, &record));
    CHECK(coffee_capture_ring_pop(&ring, &drained));
    CHECK(drained.origin == COFFEE_ORIGIN_MIRRORED);
    CHECK(coffee_capture_ring_pop(&ring, &drained));
    CHECK(drained.origin == COFFEE_ORIGIN_GENERATED);
    return 0;
}

static int test_serialized_write_bounds_lock_and_capture_completion(void) {
    const uint8_t input[] = {0x00, 0x3f, 0x80, 0xff};
    fake_writer_t blocked = {.deny_target_lock = true};
    size_t enqueued = 99;
    coffee_forward_result_t result = coffee_forward_serialized_chunk(
        COFFEE_DIR_GICAR_TO_LCC, input, sizeof(input), 2, 2,
        fake_target_lock, fake_target_unlock, fake_write, fake_abort,
        fake_pause, fake_finish, &blocked, &enqueued);
    CHECK(result == COFFEE_FORWARD_LOCK_TIMEOUT);
    CHECK(enqueued == 0);
    CHECK(blocked.write_calls == 0 && blocked.finish_calls == 0);

    fake_writer_t writer = {0};
    result = coffee_forward_serialized_chunk(
        COFFEE_DIR_GICAR_TO_LCC, input, sizeof(input), 2, 2,
        fake_target_lock, fake_target_unlock, fake_write, fake_abort,
        fake_pause, fake_finish, &writer, &enqueued);
    CHECK(result == COFFEE_FORWARD_COMPLETE);
    CHECK(enqueued == sizeof(input));
    CHECK(writer.output_length == sizeof(input));
    CHECK(memcmp(writer.output, input, sizeof(input)) == 0);
    CHECK(writer.finish_calls == 1 && writer.finish_saw_lock);
    CHECK(!writer.target_locked);
    return 0;
}

static int test_owner_reservation_preflight(void) {
    const uint32_t both = 3;
    uint32_t claimed = 0xdeadbeef;
    CHECK(coffee_owner_claim_mask(0, 0, both, both, &claimed));
    CHECK(claimed == both);

    claimed = 0xdeadbeef;
    CHECK(!coffee_owner_claim_mask(0, 1, both, both, &claimed));
    CHECK(claimed == 0xdeadbeef);
    CHECK(!coffee_owner_claim_mask(0, 2, both, both, &claimed));
    CHECK(!coffee_owner_claim_mask(both, 0, both, both, &claimed));
    CHECK(!coffee_owner_claim_mask(0, 0, 1, both, &claimed));
    return 0;
}

static int test_candidate_uart_config_and_revision_validation(void) {
    const uint64_t pins = (UINT64_C(1) << 1) | (UINT64_C(1) << 2) |
        (UINT64_C(1) << 5) | (UINT64_C(1) << 6) | (UINT64_C(1) << 7) |
        (UINT64_C(1) << 8) | (UINT64_C(1) << 9) | (UINT64_C(1) << 10) |
        (UINT64_C(1) << 17) | (UINT64_C(1) << 18);
    coffee_uart_config_t ports[2] = {
        {0, 8, 9, 9600, 8, -1, 1, true, true},
        {1, 18, 17, 9600, 8, -1, 1, true, true},
    };
    CHECK(coffee_validate_uart_pair(ports, pins, 1200, 115200));
    ports[0].rx = 6;
    ports[0].tx = 5;
    ports[0].baudrate = 19200;
    ports[0].bits = 7;
    ports[0].parity = 0;
    ports[0].stop = 2;
    CHECK(coffee_validate_uart_pair(ports, pins, 1200, 115200));

    ports[0].id = 1;
    CHECK(!coffee_validate_uart_pair(ports, pins, 1200, 115200));
    ports[0].id = 0;
    ports[0].rx = 4;
    CHECK(!coffee_validate_uart_pair(ports, pins, 1200, 115200));
    ports[0].rx = 6;
    ports[0].tx = 18;
    CHECK(!coffee_validate_uart_pair(ports, pins, 1200, 115200));
    ports[0].tx = 5;
    ports[0].baudrate = 115201;
    CHECK(!coffee_validate_uart_pair(ports, pins, 1200, 115200));
    ports[0].baudrate = 19200;
    ports[0].bits = 9;
    CHECK(!coffee_validate_uart_pair(ports, pins, 1200, 115200));
    ports[0].bits = 7;
    ports[0].parity = 2;
    CHECK(!coffee_validate_uart_pair(ports, pins, 1200, 115200));
    ports[0].parity = 0;
    ports[0].stop = 3;
    CHECK(!coffee_validate_uart_pair(ports, pins, 1200, 115200));

    const char revision[] =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    CHECK(coffee_profile_revision_matches(revision, revision));
    CHECK(!coffee_profile_revision_matches(revision,
        "1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    CHECK(!coffee_profile_revision_matches("bad", "bad"));
    return 0;
}

typedef struct {
    bool reserve_conflict;
    int install_fail_port;
    int install_partial_port;
    int create_fail_direction;
    int join_fail_direction;
    int drain_fail_port;
    int delete_fail_port;
    unsigned reserve_calls;
    unsigned install_calls[COFFEE_TRANSPORT_PORTS];
    unsigned create_calls[COFFEE_TRANSPORT_PORTS];
    unsigned join_calls[COFFEE_TRANSPORT_PORTS];
    unsigned drain_calls[COFFEE_TRANSPORT_PORTS];
    unsigned delete_calls[COFFEE_TRANSPORT_PORTS];
    unsigned stop_calls;
    unsigned release_calls;
    bool reserved;
    char trace[128];
    size_t trace_length;
} fake_lifecycle_t;

static void trace(fake_lifecycle_t *fake, char value) {
    if (fake->trace_length < sizeof(fake->trace)) {
        fake->trace[fake->trace_length++] = value;
    }
}

static int fake_reserve(void *context) {
    fake_lifecycle_t *fake = context;
    fake->reserve_calls++;
    trace(fake, 'A');
    if (fake->reserve_conflict) {
        return -1;
    }
    fake->reserved = true;
    return 0;
}

static int fake_install(void *context, unsigned port, const void *config) {
    fake_lifecycle_t *fake = context;
    (void)config;
    fake->install_calls[port]++;
    trace(fake, (char)('0' + port));
    if ((int)port == fake->install_partial_port) {
        return COFFEE_INSTALL_PARTIAL;
    }
    if ((int)port == fake->install_fail_port) {
        return -1;
    }
    return 0;
}

static int fake_create(void *context, unsigned direction) {
    fake_lifecycle_t *fake = context;
    fake->create_calls[direction]++;
    trace(fake, (char)('a' + direction));
    return (int)direction == fake->create_fail_direction ? -1 : 0;
}

static void fake_request_stop(void *context) {
    fake_lifecycle_t *fake = context;
    fake->stop_calls++;
    trace(fake, 'S');
}

static int fake_join(void *context, unsigned direction, uint32_t timeout_ms) {
    fake_lifecycle_t *fake = context;
    (void)timeout_ms;
    fake->join_calls[direction]++;
    trace(fake, (char)('J' + direction));
    return (int)direction == fake->join_fail_direction ? -1 : 0;
}

static int fake_drain(void *context, unsigned port, uint32_t timeout_ms) {
    fake_lifecycle_t *fake = context;
    (void)timeout_ms;
    fake->drain_calls[port]++;
    trace(fake, (char)('d' + port));
    return (int)port == fake->drain_fail_port ? -1 : 0;
}

static int fake_delete(void *context, unsigned port) {
    fake_lifecycle_t *fake = context;
    fake->delete_calls[port]++;
    trace(fake, (char)('x' + port));
    return (int)port == fake->delete_fail_port ? -1 : 0;
}

static void fake_release(void *context) {
    fake_lifecycle_t *fake = context;
    fake->release_calls++;
    fake->reserved = false;
    trace(fake, 'R');
}

static const coffee_lifecycle_ops_t lifecycle_ops = {
    .reserve_both = fake_reserve,
    .install_port = fake_install,
    .create_worker = fake_create,
    .request_stop = fake_request_stop,
    .join_worker = fake_join,
    .drain_tx = fake_drain,
    .delete_driver = fake_delete,
    .release_both = fake_release,
};

static void reset_fake_lifecycle(fake_lifecycle_t *fake) {
    memset(fake, 0, sizeof(*fake));
    fake->install_fail_port = -1;
    fake->install_partial_port = -1;
    fake->create_fail_direction = -1;
    fake->join_fail_direction = -1;
    fake->drain_fail_port = -1;
    fake->delete_fail_port = -1;
}

static int start_lifecycle(coffee_lifecycle_t *lifecycle,
                           fake_lifecycle_t *fake) {
    static const int port_configs[COFFEE_TRANSPORT_PORTS] = {0, 1};
    const void *configs[COFFEE_TRANSPORT_PORTS] = {
        &port_configs[0], &port_configs[1],
    };
    return coffee_lifecycle_start(lifecycle, &lifecycle_ops, fake, configs);
}

typedef struct {
    bool constructor_in_progress;
    bool driver_installed;
    bool native_reserved;
    unsigned claims;
    unsigned releases;
} fake_uart_guard_t;

static bool fake_uart_preclaim(void *context) {
    fake_uart_guard_t *guard = context;
    guard->claims++;
    if (guard->constructor_in_progress || guard->driver_installed ||
        guard->native_reserved) {
        return false;
    }
    guard->native_reserved = true;
    return true;
}

static void fake_uart_release(void *context) {
    fake_uart_guard_t *guard = context;
    guard->releases++;
    guard->native_reserved = false;
}

typedef struct {
    const coffee_lifecycle_t *actual;
    coffee_state_t published[2];
    coffee_state_t actual_at_publish[2];
    unsigned count;
} fake_lifecycle_publication_t;

static void fake_publish_lifecycle(void *context,
                                   const coffee_lifecycle_t *snapshot) {
    fake_lifecycle_publication_t *publication = context;
    if (publication->count < 2) {
        publication->published[publication->count] = snapshot->state;
        publication->actual_at_publish[publication->count] =
            publication->actual->state;
    }
    publication->count++;
}

static int test_preclaim_transfer_and_failure_rollback(void) {
    coffee_reservation_t reservation = {COFFEE_RESERVATION_NONE};
    fake_uart_guard_t guard = {.constructor_in_progress = true};
    CHECK(coffee_reservation_preclaim(&reservation, fake_uart_preclaim,
                                      &guard) == COFFEE_ERR_BUSY);
    CHECK(reservation.state == COFFEE_RESERVATION_NONE);
    CHECK(!guard.native_reserved && guard.releases == 0);

    guard.constructor_in_progress = false;
    CHECK(coffee_reservation_preclaim(&reservation, fake_uart_preclaim,
                                      &guard) == COFFEE_OK);
    CHECK(reservation.state == COFFEE_RESERVATION_PRECLAIMED);
    CHECK(guard.native_reserved);
    CHECK(coffee_reservation_preclaim(&reservation, fake_uart_preclaim,
                                      &guard) == COFFEE_ERR_BUSY);
    CHECK(guard.claims == 2 && guard.releases == 0);

    CHECK(coffee_reservation_transfer_to_lifecycle(&reservation));
    CHECK(reservation.state == COFFEE_RESERVATION_LIFECYCLE);
    CHECK(!coffee_reservation_transfer_to_lifecycle(&reservation));
    coffee_reservation_release(&reservation, fake_uart_release, &guard);
    CHECK(reservation.state == COFFEE_RESERVATION_NONE);
    CHECK(!guard.native_reserved && guard.releases == 1);

    guard.driver_installed = true;
    CHECK(coffee_reservation_preclaim(&reservation, fake_uart_preclaim,
                                      &guard) == COFFEE_ERR_BUSY);
    CHECK(reservation.state == COFFEE_RESERVATION_NONE);
    CHECK(!guard.native_reserved && guard.releases == 1);
    guard.driver_installed = false;

    CHECK(coffee_reservation_preclaim(&reservation, fake_uart_preclaim,
                                      &guard) == COFFEE_OK);
    coffee_reservation_release(&reservation, fake_uart_release, &guard);
    CHECK(reservation.state == COFFEE_RESERVATION_NONE);
    CHECK(!guard.native_reserved && guard.releases == 2);
    return 0;
}

static int test_production_lifecycle_start_snapshot_preserves_admission(void) {
    coffee_lifecycle_t lifecycle;
    fake_lifecycle_t fake;
    static const int port_configs[COFFEE_TRANSPORT_PORTS] = {0, 1};
    const void *configs[COFFEE_TRANSPORT_PORTS] = {
        &port_configs[0], &port_configs[1],
    };
    coffee_lifecycle_init(&lifecycle);
    reset_fake_lifecycle(&fake);
    fake_lifecycle_publication_t publication = {.actual = &lifecycle};

    int result = coffee_lifecycle_start_with_snapshot(
        &lifecycle, &lifecycle_ops, &fake, configs,
        fake_publish_lifecycle, &publication);
    CHECK(result == COFFEE_OK);
    CHECK(publication.count == 2);
    CHECK(publication.published[0] == COFFEE_STATE_STARTING);
    CHECK(publication.actual_at_publish[0] == COFFEE_STATE_STOPPED);
    CHECK(publication.published[1] == COFFEE_STATE_RUNNING);
    CHECK(publication.actual_at_publish[1] == COFFEE_STATE_RUNNING);
    CHECK(fake.reserve_calls == 1 && fake.install_calls[0] == 1);
    CHECK(lifecycle.state == COFFEE_STATE_RUNNING);

    CHECK(coffee_lifecycle_stop(&lifecycle, &lifecycle_ops, &fake, 100, 100) ==
          COFFEE_OK);
    coffee_lifecycle_fault(&lifecycle, COFFEE_ERR_TX_IO);
    reset_fake_lifecycle(&fake);
    publication.count = 0;
    publication.actual = &lifecycle;
    CHECK(coffee_lifecycle_start_with_snapshot(
        &lifecycle, &lifecycle_ops, &fake, configs,
        fake_publish_lifecycle, &publication) == COFFEE_OK);
    CHECK(publication.published[0] == COFFEE_STATE_STARTING);
    CHECK(publication.actual_at_publish[0] == COFFEE_STATE_FAULT);
    CHECK(publication.published[1] == COFFEE_STATE_RUNNING);
    return 0;
}

static size_t first_trace_index(const fake_lifecycle_t *fake, char value) {
    for (size_t i = 0; i < fake->trace_length; i++) {
        if (fake->trace[i] == value) {
            return i;
        }
    }
    return (size_t)-1;
}

static int test_lifecycle_conflict_and_partial_install_rollback(void) {
    coffee_lifecycle_t lifecycle;
    fake_lifecycle_t fake;
    coffee_lifecycle_init(&lifecycle);
    reset_fake_lifecycle(&fake);
    fake.reserve_conflict = true;
    CHECK(start_lifecycle(&lifecycle, &fake) == COFFEE_ERR_BUSY);
    CHECK(fake.reserve_calls == 1);
    CHECK(fake.install_calls[0] == 0 && fake.install_calls[1] == 0);
    CHECK(fake.delete_calls[0] == 0 && fake.delete_calls[1] == 0);
    CHECK(fake.release_calls == 0);
    CHECK(lifecycle.state == COFFEE_STATE_STOPPED);

    coffee_lifecycle_init(&lifecycle);
    reset_fake_lifecycle(&fake);
    fake.install_partial_port = 1;
    CHECK(start_lifecycle(&lifecycle, &fake) == COFFEE_ERR_INSTALL);
    CHECK(fake.create_calls[0] == 0 && fake.create_calls[1] == 0);
    CHECK(fake.delete_calls[0] == 1 && fake.delete_calls[1] == 1);
    CHECK(fake.release_calls == 1 && !fake.reserved);
    CHECK(lifecycle.state == COFFEE_STATE_STOPPED);
    return 0;
}

static int test_lifecycle_worker_cleanup_and_join_order(void) {
    coffee_lifecycle_t lifecycle;
    fake_lifecycle_t fake;
    coffee_lifecycle_init(&lifecycle);
    reset_fake_lifecycle(&fake);
    fake.create_fail_direction = 1;
    CHECK(start_lifecycle(&lifecycle, &fake) == COFFEE_ERR_WORKER_CREATE);
    CHECK(fake.stop_calls == 1);
    CHECK(fake.join_calls[0] == 1 && fake.join_calls[1] == 0);
    CHECK(fake.delete_calls[0] == 1 && fake.delete_calls[1] == 1);
    CHECK(first_trace_index(&fake, 'J') < first_trace_index(&fake, 'x'));
    CHECK(fake.release_calls == 1 && !fake.reserved);
    CHECK(lifecycle.state == COFFEE_STATE_STOPPED);
    return 0;
}

static int test_lifecycle_fault_stop_retry_and_idempotence(void) {
    coffee_lifecycle_t lifecycle;
    fake_lifecycle_t fake;
    coffee_lifecycle_init(&lifecycle);
    reset_fake_lifecycle(&fake);
    CHECK(start_lifecycle(&lifecycle, &fake) == COFFEE_OK);
    CHECK(lifecycle.state == COFFEE_STATE_RUNNING);
    fake.join_fail_direction = 0;
    coffee_lifecycle_fault(&lifecycle, COFFEE_ERR_TX_IO);
    CHECK(coffee_lifecycle_stop(&lifecycle, &lifecycle_ops, &fake, 100, 100) ==
          COFFEE_ERR_WORKER_STOP);
    CHECK(lifecycle.state == COFFEE_STATE_FAULT);
    CHECK(fake.delete_calls[0] == 0 && fake.delete_calls[1] == 0);
    CHECK(fake.reserved);

    fake.join_fail_direction = -1;
    CHECK(coffee_lifecycle_stop(&lifecycle, &lifecycle_ops, &fake, 100, 100) ==
          COFFEE_OK);
    CHECK(lifecycle.state == COFFEE_STATE_FAULT);
    CHECK(lifecycle.worker_mask == 0 && lifecycle.installed_mask == 0);
    CHECK(!fake.reserved && fake.release_calls == 1);
    unsigned deletes = fake.delete_calls[0] + fake.delete_calls[1];
    size_t trace_length = fake.trace_length;
    CHECK(coffee_lifecycle_stop(&lifecycle, &lifecycle_ops, &fake, 100, 100) ==
          COFFEE_OK);
    CHECK(fake.trace_length == trace_length);
    CHECK(fake.delete_calls[0] + fake.delete_calls[1] == deletes);
    CHECK(start_lifecycle(&lifecycle, &fake) == COFFEE_OK);
    CHECK(lifecycle.state == COFFEE_STATE_RUNNING);
    return 0;
}

static int test_lifecycle_drain_timeout_is_reported_after_cleanup(void) {
    coffee_lifecycle_t lifecycle;
    fake_lifecycle_t fake;
    coffee_lifecycle_init(&lifecycle);
    reset_fake_lifecycle(&fake);
    CHECK(start_lifecycle(&lifecycle, &fake) == COFFEE_OK);
    fake.drain_fail_port = 1;
    CHECK(coffee_lifecycle_stop(&lifecycle, &lifecycle_ops, &fake, 100, 100) ==
          COFFEE_ERR_TX_DRAIN);
    CHECK(lifecycle.state == COFFEE_STATE_STOPPED);
    CHECK(!lifecycle.tx_drain_complete);
    CHECK(lifecycle.tx_wire_completion_unknown);
    CHECK(lifecycle.installed_mask == 0 && lifecycle.worker_mask == 0);
    CHECK(!fake.reserved);
    return 0;
}

int main(void) {
    CHECK(test_partial_forwarding() == 0);
    CHECK(test_capture_full_does_not_hold_forwarding() == 0);
    CHECK(test_capture_jsonl_preserves_origin_and_timestamps() == 0);
    CHECK(test_control_capture_links_original_and_applied_views() == 0);
    CHECK(test_machine_event_ring_has_independent_cursors_and_explicit_gaps() == 0);
    CHECK(test_forward_errors_are_bounded_and_report_prefix() == 0);
    CHECK(test_generated_egress_validation() == 0);
    CHECK(test_serialized_write_bounds_lock_and_capture_completion() == 0);
    CHECK(test_owner_reservation_preflight() == 0);
    CHECK(test_candidate_uart_config_and_revision_validation() == 0);
    CHECK(test_preclaim_transfer_and_failure_rollback() == 0);
    CHECK(test_production_lifecycle_start_snapshot_preserves_admission() == 0);
    CHECK(test_lifecycle_conflict_and_partial_install_rollback() == 0);
    CHECK(test_lifecycle_worker_cleanup_and_join_order() == 0);
    CHECK(test_lifecycle_fault_stop_retry_and_idempotence() == 0);
    CHECK(test_lifecycle_drain_timeout_is_reported_after_cleanup() == 0);
    puts("PASS native transport core witnesses");
    return 0;
}
