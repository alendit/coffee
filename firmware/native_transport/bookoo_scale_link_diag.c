#include "bookoo_scale_link_diag.h"

#include <string.h>

void coffee_scale_link_diag_init(coffee_scale_link_diag_t *diag) {
    if (diag != NULL) memset(diag, 0, sizeof(*diag));
}

uint32_t coffee_scale_link_diag_record(coffee_scale_link_diag_t *diag,
                                       const coffee_scale_link_diag_event_t *event) {
    if (diag == NULL || event == NULL) return 0;

    coffee_scale_link_diag_event_t copy = *event;
    if (diag->next_sequence != UINT32_MAX) {
        diag->next_sequence++;
    } else {
        diag->next_sequence = 1;
    }
    copy.sequence = diag->next_sequence;
    diag->entries[diag->next_index] = copy;
    diag->next_index = (uint8_t)((diag->next_index + 1U) %
                                 COFFEE_SCALE_LINK_DIAG_CAPACITY);
    if (diag->count < COFFEE_SCALE_LINK_DIAG_CAPACITY) {
        diag->count++;
    } else if (diag->overwritten != UINT32_MAX) {
        diag->overwritten++;
    }
    return copy.sequence;
}

void coffee_scale_link_diag_record_termination(
    coffee_scale_link_diag_t *diag, uint64_t time_us,
    uint16_t connection_handle, uint32_t generation, uint8_t origin,
    uint8_t requested_reason, int32_t result) {
    if (diag == NULL) return;
    coffee_scale_link_diag_event_t event = { 0 };
    event.time_us = time_us;
    event.generation = generation;
    event.connection_handle = connection_handle;
    event.kind = COFFEE_SCALE_LINK_DIAG_TERMINATE_ATTEMPT;
    event.origin = origin;
    event.requested_reason = requested_reason;
    event.status = result;
    uint32_t sequence = coffee_scale_link_diag_record(diag, &event);

    /* A failed attempt remains visible in the ring but cannot claim a later
     * disconnection. Correlation uses the exact handle and generation. */
    if (result == 0) {
        diag->pending_active = true;
        diag->pending_sequence = sequence;
        diag->pending_connection_handle = connection_handle;
        diag->pending_generation = generation;
        diag->pending_origin = origin;
        diag->pending_reason = requested_reason;
    }
}

void coffee_scale_link_diag_record_disconnect(
    coffee_scale_link_diag_t *diag, uint64_t time_us,
    uint16_t connection_handle, uint32_t generation, int32_t reason) {
    if (diag == NULL) return;
    coffee_scale_link_diag_event_t event = { 0 };
    event.time_us = time_us;
    event.generation = generation;
    event.connection_handle = connection_handle;
    event.kind = COFFEE_SCALE_LINK_DIAG_DISCONNECT;
    event.status = reason;
    if (diag->pending_active &&
        diag->pending_connection_handle == connection_handle &&
        diag->pending_generation == generation) {
        event.flags |= COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED;
        event.cause_sequence = diag->pending_sequence;
        event.correlated_origin = diag->pending_origin;
        event.correlated_reason = diag->pending_reason;
        diag->pending_active = false;
    }
    (void)coffee_scale_link_diag_record(diag, &event);
}

void coffee_scale_link_diag_record_termination_failure(
    coffee_scale_link_diag_t *diag, uint64_t time_us,
    uint16_t connection_handle, uint32_t generation, int32_t status) {
    if (diag == NULL) return;
    coffee_scale_link_diag_event_t event = { 0 };
    event.time_us = time_us;
    event.generation = generation;
    event.connection_handle = connection_handle;
    event.kind = COFFEE_SCALE_LINK_DIAG_TERMINATE_FAILURE;
    event.status = status;
    if (diag->pending_active &&
        diag->pending_connection_handle == connection_handle &&
        diag->pending_generation == generation) {
        event.flags |= COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED;
        event.cause_sequence = diag->pending_sequence;
        event.correlated_origin = diag->pending_origin;
        event.correlated_reason = diag->pending_reason;
        diag->pending_active = false;
    }
    (void)coffee_scale_link_diag_record(diag, &event);
}

void coffee_scale_link_diag_snapshot(
    const coffee_scale_link_diag_t *diag,
    coffee_scale_link_diag_snapshot_t *snapshot) {
    if (diag == NULL || snapshot == NULL) return;
    snapshot->count = diag->count;
    snapshot->overwritten = diag->overwritten;
    snapshot->next_sequence = diag->next_sequence;
    snapshot->pending_sequence = diag->pending_sequence;
    snapshot->pending_generation = diag->pending_generation;
    snapshot->pending_connection_handle = diag->pending_connection_handle;
    snapshot->pending_origin = diag->pending_origin;
    snapshot->pending_reason = diag->pending_reason;
    snapshot->pending_active = diag->pending_active;
    uint8_t first = (uint8_t)((diag->next_index +
        COFFEE_SCALE_LINK_DIAG_CAPACITY - diag->count) %
        COFFEE_SCALE_LINK_DIAG_CAPACITY);
    uint8_t first_count = (uint8_t)(COFFEE_SCALE_LINK_DIAG_CAPACITY - first);
    if (first_count > diag->count) first_count = diag->count;
    memcpy(snapshot->events, &diag->entries[first],
           first_count * sizeof(snapshot->events[0]));
    uint8_t second_count = (uint8_t)(diag->count - first_count);
    if (second_count != 0) {
        memcpy(&snapshot->events[first_count], diag->entries,
               second_count * sizeof(snapshot->events[0]));
    }
}

void coffee_scale_link_diag_sort_snapshot(
    coffee_scale_link_diag_snapshot_t *snapshot) {
    if (snapshot == NULL) return;
    for (uint8_t index = 1; index < snapshot->count; index++) {
        coffee_scale_link_diag_event_t event = snapshot->events[index];
        uint8_t position = index;
        while (position > 0) {
            const coffee_scale_link_diag_event_t *previous =
                &snapshot->events[position - 1];
            if (previous->time_us < event.time_us ||
                (previous->time_us == event.time_us &&
                 previous->sequence <= event.sequence)) {
                break;
            }
            snapshot->events[position] = *previous;
            position--;
        }
        snapshot->events[position] = event;
    }
}

const char *coffee_scale_link_diag_kind_name(uint8_t kind) {
    switch (kind) {
        case COFFEE_SCALE_LINK_DIAG_CONNECT: return "connect";
        case COFFEE_SCALE_LINK_DIAG_CONN_UPDATE_REQUEST:
            return "conn_update_request";
        case COFFEE_SCALE_LINK_DIAG_L2CAP_UPDATE_REQUEST:
            return "l2cap_update_request";
        case COFFEE_SCALE_LINK_DIAG_CONN_UPDATE: return "conn_update";
        case COFFEE_SCALE_LINK_DIAG_ENCRYPTION_CHANGE:
            return "encryption_change";
        case COFFEE_SCALE_LINK_DIAG_TERMINATE_ATTEMPT:
            return "terminate_attempt";
        case COFFEE_SCALE_LINK_DIAG_TERMINATE_FAILURE:
            return "terminate_failure";
        case COFFEE_SCALE_LINK_DIAG_DISCONNECT: return "disconnect";
        default: return "unknown";
    }
}

const char *coffee_scale_link_diag_origin_name(uint8_t origin) {
    switch (origin) {
        case COFFEE_SCALE_LINK_DIAG_ORIGIN_NONE: return "none";
        case COFFEE_SCALE_LINK_DIAG_ORIGIN_RECONNECT_ERROR:
            return "reconnect_error";
        case COFFEE_SCALE_LINK_DIAG_ORIGIN_MANUAL_SCAN: return "manual_scan";
        case COFFEE_SCALE_LINK_DIAG_ORIGIN_SELECT: return "select";
        default: return "unknown";
    }
}
