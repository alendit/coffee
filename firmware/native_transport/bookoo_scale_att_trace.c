#include "bookoo_scale_att_trace.h"

#include <limits.h>
#include <string.h>

#define COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_BITS 10U
#define COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_MASK \
    ((1ULL << COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_BITS) - 1ULL)
#define COFFEE_SCALE_ATT_TRACE_COOKIE_MAX_SERIAL \
    (UINT64_MAX >> COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_BITS)

static void saturating_increment(uint32_t *value) {
    if (*value != UINT32_MAX) (*value)++;
}

static bool capture_is_active(const coffee_scale_att_trace_t *trace) {
    return trace != NULL &&
        (trace->state == COFFEE_SCALE_ATT_TRACE_ARMED ||
         trace->state == COFFEE_SCALE_ATT_TRACE_CAPTURING);
}

static bool connection_matches(const coffee_scale_att_trace_t *trace,
                               uint16_t connection_handle,
                               uint32_t connection_generation) {
    return trace != NULL && trace->connection_handle == connection_handle &&
        trace->connection_generation == connection_generation;
}

static uint64_t record_begin(coffee_scale_att_trace_t *trace,
                             coffee_scale_att_trace_record_t **record,
                             uint64_t time_us, uint8_t direction,
                             uint16_t connection_handle,
                             uint32_t connection_generation, uint16_t cid) {
    uint32_t index;
    if (trace == NULL || record == NULL) return 0;
    if (trace->state == COFFEE_SCALE_ATT_TRACE_CAPTURING &&
        time_us >= trace->arm_deadline_us) {
        trace->state = COFFEE_SCALE_ATT_TRACE_EXPIRED;
        trace->stopped_at_us = time_us;
        return 0;
    }
    if (trace->state != COFFEE_SCALE_ATT_TRACE_CAPTURING ||
        !connection_matches(trace, connection_handle,
                            connection_generation)) {
        if (trace->state == COFFEE_SCALE_ATT_TRACE_FULL &&
            connection_matches(trace, connection_handle,
                                connection_generation)) {
            saturating_increment(&trace->dropped_packets);
        }
        return 0;
    }
    if (trace->record_count >= trace->capacity) {
        trace->state = COFFEE_SCALE_ATT_TRACE_FULL;
        trace->stopped_at_us = time_us;
        saturating_increment(&trace->dropped_packets);
        return 0;
    }

    index = trace->record_count++;
    *record = &trace->records[index];
    (*record)->time_us = time_us;
    (*record)->connection_generation = connection_generation;
    (*record)->connection_handle = connection_handle;
    (*record)->cid = cid;
    (*record)->direction = direction;
    (*record)->flags = COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING;
    (*record)->result = COFFEE_SCALE_ATT_TRACE_PENDING_RESULT;
    (*record)->pdu_length = 0;
    (*record)->captured_length = 0;
    if (trace->record_count == trace->capacity) {
        trace->state = COFFEE_SCALE_ATT_TRACE_FULL;
        trace->stopped_at_us = time_us;
    }
    return (trace->completion_serial <<
            COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_BITS) |
        (uint64_t)(index + 1U);
}

void coffee_scale_att_trace_init(coffee_scale_att_trace_t *trace) {
    if (trace != NULL) memset(trace, 0, sizeof(*trace));
}

bool coffee_scale_att_trace_set_storage(
    coffee_scale_att_trace_t *trace, coffee_scale_att_trace_record_t *records,
    uint16_t capacity) {
    if (trace == NULL || records == NULL || capacity == 0 ||
        capacity > COFFEE_SCALE_ATT_TRACE_CAPACITY ||
        trace->state == COFFEE_SCALE_ATT_TRACE_ARMED ||
        trace->state == COFFEE_SCALE_ATT_TRACE_CAPTURING ||
        trace->writers != 0) {
        return false;
    }
    if (trace->records != NULL) {
        return trace->records == records && trace->capacity == capacity;
    }
    trace->records = records;
    trace->capacity = capacity;
    return true;
}

bool coffee_scale_att_trace_arm(coffee_scale_att_trace_t *trace,
                                uint32_t capture_id, uint64_t now_us,
                                uint32_t duration_ms) {
    if (trace == NULL || trace->records == NULL || trace->capacity == 0 ||
        capture_id == 0 || duration_ms == 0 ||
        duration_ms > COFFEE_SCALE_ATT_TRACE_MAX_DURATION_MS ||
        capture_id == trace->capture_id ||
        trace->completion_serial >= COFFEE_SCALE_ATT_TRACE_COOKIE_MAX_SERIAL ||
        trace->state == COFFEE_SCALE_ATT_TRACE_ARMED ||
        trace->state == COFFEE_SCALE_ATT_TRACE_CAPTURING ||
        trace->writers != 0) {
        return false;
    }
    trace->arm_deadline_us = now_us > UINT64_MAX -
        (uint64_t)duration_ms * 1000ULL ? UINT64_MAX :
        now_us + (uint64_t)duration_ms * 1000ULL;
    trace->armed_at_us = now_us;
    trace->connection_birth_at_us = 0;
    trace->connection_birth_seen = false;
    trace->connected_at_us = 0;
    trace->stopped_at_us = 0;
    trace->gattc_timeout_at_us = 0;
    trace->completion_serial++;
    trace->capture_id = capture_id;
    trace->connection_generation = 0;
    trace->record_count = 0;
    trace->dropped_packets = 0;
    trace->truncated_packets = 0;
    trace->copy_failures = 0;
    trace->stale_completions = 0;
    trace->connection_handle = 0;
    trace->disconnect_status = 0;
    trace->gattc_timeout_handle = 0;
    trace->gattc_timeout_cid = 0;
    trace->gattc_timeout_generation = 0;
    trace->gattc_timeout_status = 0;
    trace->terminate_result = 0;
    trace->state = COFFEE_SCALE_ATT_TRACE_ARMED;
    trace->gattc_timeout_opcode = 0;
    trace->gattc_timeout_reason = 0;
    trace->gattc_timeout_seen = false;
    return true;
}

bool coffee_scale_att_trace_connected(coffee_scale_att_trace_t *trace,
                                      uint16_t connection_handle,
                                      uint32_t connection_generation,
                                      uint64_t now_us) {
    if (trace == NULL || connection_generation == 0) {
        return false;
    }
    if (trace->state == COFFEE_SCALE_ATT_TRACE_CAPTURING &&
        connection_matches(trace, connection_handle,
                           connection_generation) &&
        trace->connection_birth_seen) {
        if (now_us >= trace->arm_deadline_us) {
            trace->state = COFFEE_SCALE_ATT_TRACE_EXPIRED;
            trace->stopped_at_us = now_us;
            return false;
        }
        trace->connected_at_us = now_us;
        return true;
    }
    if (trace->state != COFFEE_SCALE_ATT_TRACE_ARMED) return false;
    if (now_us >= trace->arm_deadline_us) {
        trace->state = COFFEE_SCALE_ATT_TRACE_EXPIRED;
        trace->stopped_at_us = now_us;
        return false;
    }
    trace->connection_handle = connection_handle;
    trace->connection_generation = connection_generation;
    trace->connected_at_us = now_us;
    trace->state = COFFEE_SCALE_ATT_TRACE_CAPTURING;
    return true;
}

bool coffee_scale_att_trace_bind_birth(coffee_scale_att_trace_t *trace,
                                       uint16_t connection_handle,
                                       uint32_t connection_generation,
                                       uint64_t now_us) {
    if (trace == NULL || trace->state != COFFEE_SCALE_ATT_TRACE_ARMED ||
        connection_generation == 0) {
        return false;
    }
    if (now_us >= trace->arm_deadline_us) {
        trace->state = COFFEE_SCALE_ATT_TRACE_EXPIRED;
        trace->stopped_at_us = now_us;
        return false;
    }
    trace->connection_handle = connection_handle;
    trace->connection_generation = connection_generation;
    trace->connection_birth_at_us = now_us;
    trace->connection_birth_seen = true;
    trace->state = COFFEE_SCALE_ATT_TRACE_CAPTURING;
    return true;
}

uint64_t coffee_scale_att_trace_reserve_packet(
    coffee_scale_att_trace_t *trace, uint64_t time_us, uint8_t direction,
    uint16_t connection_handle, uint32_t connection_generation, uint16_t cid,
    size_t pdu_length, uint8_t **destination, uint16_t *copy_length) {
    coffee_scale_att_trace_record_t *record = NULL;
    if (destination == NULL || copy_length == NULL) return 0;
    *destination = NULL;
    *copy_length = 0;
    uint64_t cookie = record_begin(trace, &record, time_us, direction,
        connection_handle, connection_generation, cid);
    if (cookie == 0) return 0;

    size_t captured_length = pdu_length;
    record->pdu_length = pdu_length > UINT32_MAX ? UINT32_MAX :
        (uint32_t)pdu_length;
    if (captured_length > COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES) {
        captured_length = COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES;
        record->flags |= COFFEE_SCALE_ATT_TRACE_FLAG_TRUNCATED;
        saturating_increment(&trace->truncated_packets);
    }
    record->captured_length = (uint16_t)captured_length;
    *destination = record->pdu;
    *copy_length = (uint16_t)captured_length;
    if (captured_length != 0) {
        record->flags |= COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING;
        trace->writers++;
    }
    return cookie;
}

bool coffee_scale_att_trace_complete_copy(coffee_scale_att_trace_t *trace,
                                          uint64_t cookie, bool copied) {
    uint64_t completion_serial =
        cookie >> COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_BITS;
    uint32_t sequence = (uint32_t)(cookie &
        COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_MASK);
    if (trace == NULL || cookie == 0 ||
        completion_serial != trace->completion_serial || sequence == 0 ||
        sequence > trace->record_count) {
        if (trace != NULL) saturating_increment(&trace->stale_completions);
        return false;
    }
    coffee_scale_att_trace_record_t *record = &trace->records[sequence - 1U];
    if ((record->flags & COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING) == 0) {
        saturating_increment(&trace->stale_completions);
        return false;
    }
    if (trace->writers != 0) trace->writers--;
    if (!copied) {
        record->captured_length = 0;
        record->flags |= COFFEE_SCALE_ATT_TRACE_FLAG_COPY_FAILED;
        saturating_increment(&trace->copy_failures);
    }
    record->flags &= (uint8_t)~COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING;
    return true;
}

uint64_t coffee_scale_att_trace_begin_packet(
    coffee_scale_att_trace_t *trace, uint64_t time_us, uint8_t direction,
    uint16_t connection_handle, uint32_t connection_generation, uint16_t cid,
    size_t pdu_length, coffee_scale_att_trace_copy_fn copy, void *context) {
    uint8_t *destination = NULL;
    uint16_t copy_length = 0;
    uint64_t cookie = coffee_scale_att_trace_reserve_packet(
        trace, time_us, direction, connection_handle, connection_generation,
        cid, pdu_length, &destination, &copy_length);
    if (cookie == 0) return 0;
    if (copy_length != 0) {
        bool copied = copy != NULL &&
            copy(context, copy_length, destination) == 0;
        (void)coffee_scale_att_trace_complete_copy(trace, cookie, copied);
    }
    return cookie;
}

uint64_t coffee_scale_att_trace_receive_fault(
    coffee_scale_att_trace_t *trace, uint64_t time_us,
    uint16_t connection_handle, uint32_t connection_generation, uint16_t cid,
    int32_t result) {
    coffee_scale_att_trace_record_t *record = NULL;
    uint64_t cookie = record_begin(trace, &record, time_us,
        COFFEE_SCALE_ATT_TRACE_RX, connection_handle,
        connection_generation, cid);
    if (cookie == 0) return 0;
    record->flags |= COFFEE_SCALE_ATT_TRACE_FLAG_COPY_FAILED |
        COFFEE_SCALE_ATT_TRACE_FLAG_NO_PDU;
    record->captured_length = 0;
    saturating_increment(&trace->copy_failures);
    (void)coffee_scale_att_trace_finish_packet(trace, cookie, result);
    return cookie;
}

bool coffee_scale_att_trace_finish_packet(coffee_scale_att_trace_t *trace,
                                          uint64_t cookie, int32_t result) {
    uint64_t completion_serial =
        cookie >> COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_BITS;
    uint32_t sequence = (uint32_t)(cookie &
        COFFEE_SCALE_ATT_TRACE_COOKIE_INDEX_MASK);
    if (trace == NULL || cookie == 0 ||
        completion_serial != trace->completion_serial || sequence == 0 ||
        sequence > trace->record_count) {
        if (trace != NULL) saturating_increment(&trace->stale_completions);
        return false;
    }
    coffee_scale_att_trace_record_t *record = &trace->records[sequence - 1U];
    if ((record->flags & COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING) != 0) {
        return false;
    }
    if ((record->flags & COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING) == 0) {
        saturating_increment(&trace->stale_completions);
        return false;
    }
    record->result = result;
    record->flags &= (uint8_t)~COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING;
    return true;
}

bool coffee_scale_att_trace_stop(coffee_scale_att_trace_t *trace,
                                 uint64_t now_us) {
    if (!capture_is_active(trace)) return false;
    trace->state = COFFEE_SCALE_ATT_TRACE_STOPPED;
    trace->stopped_at_us = now_us;
    return true;
}

bool coffee_scale_att_trace_disconnected(coffee_scale_att_trace_t *trace,
                                        uint64_t now_us,
                                        uint16_t connection_handle,
                                        uint32_t connection_generation,
                                        uint16_t status) {
    if (trace == NULL || trace->state == COFFEE_SCALE_ATT_TRACE_EMPTY ||
        trace->state == COFFEE_SCALE_ATT_TRACE_ARMED ||
        !connection_matches(trace, connection_handle,
                            connection_generation)) {
        return false;
    }
    trace->disconnect_status = status;
    if (trace->state == COFFEE_SCALE_ATT_TRACE_CAPTURING) {
        trace->state = COFFEE_SCALE_ATT_TRACE_DISCONNECTED;
        trace->stopped_at_us = now_us;
    }
    return true;
}

bool coffee_scale_att_trace_expire(coffee_scale_att_trace_t *trace,
                                  uint64_t now_us) {
    if (!capture_is_active(trace) || now_us < trace->arm_deadline_us) {
        return false;
    }
    trace->state = COFFEE_SCALE_ATT_TRACE_EXPIRED;
    trace->stopped_at_us = now_us;
    return true;
}

bool coffee_scale_att_trace_next_deadline(
    const coffee_scale_att_trace_t *trace, uint64_t *deadline_us) {
    if (trace == NULL || deadline_us == NULL || !capture_is_active(trace) ||
        trace->arm_deadline_us == 0) {
        return false;
    }
    *deadline_us = trace->arm_deadline_us;
    return true;
}

bool coffee_scale_att_trace_record_gattc_timeout(
    coffee_scale_att_trace_t *trace, uint64_t now_us,
    uint16_t connection_handle, uint16_t cid, uint8_t opcode,
    uint32_t connection_generation, int32_t timeout_status,
    uint8_t requested_reason, int32_t terminate_result) {
    if (trace == NULL || trace->capture_id == 0 ||
        (trace->state != COFFEE_SCALE_ATT_TRACE_CAPTURING &&
         trace->state != COFFEE_SCALE_ATT_TRACE_FULL) ||
        !connection_matches(trace, connection_handle,
                            connection_generation)) {
        return false;
    }
    trace->gattc_timeout_seen = true;
    trace->gattc_timeout_at_us = now_us;
    trace->gattc_timeout_handle = connection_handle;
    trace->gattc_timeout_cid = cid;
    trace->gattc_timeout_generation = connection_generation;
    trace->gattc_timeout_opcode = opcode;
    trace->gattc_timeout_status = timeout_status;
    trace->gattc_timeout_reason = requested_reason;
    trace->terminate_result = terminate_result;
    return true;
}

void coffee_scale_att_trace_snapshot(
    const coffee_scale_att_trace_t *trace,
    coffee_scale_att_trace_snapshot_t *snapshot) {
    if (trace == NULL || snapshot == NULL) return;
    snapshot->arm_deadline_us = trace->arm_deadline_us;
    snapshot->armed_at_us = trace->armed_at_us;
    snapshot->connection_birth_at_us = trace->connection_birth_at_us;
    snapshot->connection_birth_seen = trace->connection_birth_seen;
    snapshot->connected_at_us = trace->connected_at_us;
    snapshot->stopped_at_us = trace->stopped_at_us;
    snapshot->gattc_timeout_at_us = trace->gattc_timeout_at_us;
    snapshot->capture_id = trace->capture_id;
    snapshot->connection_generation = trace->connection_generation;
    snapshot->record_count = trace->record_count;
    snapshot->dropped_packets = trace->dropped_packets;
    snapshot->truncated_packets = trace->truncated_packets;
    snapshot->copy_failures = trace->copy_failures;
    snapshot->stale_completions = trace->stale_completions;
    snapshot->capacity = trace->capacity;
    snapshot->connection_handle = trace->connection_handle;
    snapshot->disconnect_status = trace->disconnect_status;
    snapshot->gattc_timeout_handle = trace->gattc_timeout_handle;
    snapshot->gattc_timeout_cid = trace->gattc_timeout_cid;
    snapshot->gattc_timeout_generation = trace->gattc_timeout_generation;
    snapshot->gattc_timeout_status = trace->gattc_timeout_status;
    snapshot->terminate_result = trace->terminate_result;
    snapshot->state = trace->state;
    snapshot->gattc_timeout_opcode = trace->gattc_timeout_opcode;
    snapshot->gattc_timeout_reason = trace->gattc_timeout_reason;
    snapshot->gattc_timeout_seen = trace->gattc_timeout_seen;
}

size_t coffee_scale_att_trace_copy_page(
    const coffee_scale_att_trace_t *trace, uint32_t capture_id,
    uint32_t cursor, coffee_scale_att_trace_record_t *records,
    size_t record_capacity, uint32_t *next_cursor) {
    if (trace == NULL || records == NULL || next_cursor == NULL ||
        capture_id == 0 || capture_id != trace->capture_id ||
        cursor > trace->record_count || record_capacity == 0) {
        return 0;
    }
    if (record_capacity > COFFEE_SCALE_ATT_TRACE_PAGE_RECORDS) {
        record_capacity = COFFEE_SCALE_ATT_TRACE_PAGE_RECORDS;
    }
    size_t copied = 0;
    size_t copied_bytes = 0;
    uint32_t index = cursor;
    while (index < trace->record_count && copied < record_capacity) {
        const coffee_scale_att_trace_record_t *source = &trace->records[index];
        if ((source->flags & (COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING |
                              COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING)) != 0) {
            break;
        }
        size_t length = source->captured_length;
        if (copied != 0 &&
            copied_bytes + length > COFFEE_SCALE_ATT_TRACE_PAGE_BYTES) {
            break;
        }
        records[copied++] = *source;
        copied_bytes += length;
        index++;
        if (copied_bytes >= COFFEE_SCALE_ATT_TRACE_PAGE_BYTES) break;
    }
    *next_cursor = index;
    return copied;
}

bool coffee_scale_att_trace_page_complete(
    const coffee_scale_att_trace_t *trace, uint32_t cursor) {
    if (trace == NULL || cursor != trace->record_count) return false;
    return trace->state == COFFEE_SCALE_ATT_TRACE_STOPPED ||
        trace->state == COFFEE_SCALE_ATT_TRACE_DISCONNECTED ||
        trace->state == COFFEE_SCALE_ATT_TRACE_EXPIRED ||
        trace->state == COFFEE_SCALE_ATT_TRACE_FULL;
}

const char *coffee_scale_att_trace_state_name(uint8_t state) {
    switch (state) {
        case COFFEE_SCALE_ATT_TRACE_ARMED: return "armed";
        case COFFEE_SCALE_ATT_TRACE_CAPTURING: return "capturing";
        case COFFEE_SCALE_ATT_TRACE_STOPPED: return "stopped";
        case COFFEE_SCALE_ATT_TRACE_DISCONNECTED: return "disconnected";
        case COFFEE_SCALE_ATT_TRACE_EXPIRED: return "expired";
        case COFFEE_SCALE_ATT_TRACE_FULL: return "full";
        default: return "empty";
    }
}
