#include "coffee_text.h"
#include "transport_core.h"

#include <stdio.h>
#include <string.h>

void coffee_capture_ring_reset(coffee_capture_ring_t *ring) {
    if (ring != NULL) {
        memset(ring, 0, sizeof(*ring));
    }
}

bool coffee_capture_ring_push(coffee_capture_ring_t *ring,
                              const coffee_capture_record_t *record) {
    if (ring == NULL || record == NULL) {
        return false;
    }
    if (ring->count >= COFFEE_CAPTURE_RING_CAPACITY) {
        if (ring->dropped != UINT32_MAX) {
            ring->dropped++;
        }
        return false;
    }
    ring->records[ring->tail] = *record;
    ring->tail = (uint8_t)((ring->tail + 1U) % COFFEE_CAPTURE_RING_CAPACITY);
    ring->count++;
    return true;
}

bool coffee_capture_ring_pop(coffee_capture_ring_t *ring,
                             coffee_capture_record_t *record) {
    if (ring == NULL || record == NULL || ring->count == 0) {
        return false;
    }
    *record = ring->records[ring->head];
    ring->head = (uint8_t)((ring->head + 1U) % COFFEE_CAPTURE_RING_CAPACITY);
    ring->count--;
    return true;
}

bool coffee_machine_event_ring_push(coffee_machine_event_ring_t *ring,
                                    const coffee_machine_event_t *event) {
    if (ring == NULL || event == NULL || ring->sequence == UINT32_MAX) {
        if (ring != NULL && ring->lost != UINT32_MAX) ++ring->lost;
        return false;
    }
    coffee_machine_event_t value = *event;
    value.sequence = ++ring->sequence;
    if (value.frame_id == 0 && value.kind == COFFEE_MACHINE_EVENT_FRAME) {
        value.frame_id = value.sequence;
    }
    if (ring->count == COFFEE_MACHINE_EVENT_CAPACITY) {
        ring->head = (uint8_t)((ring->head + 1U) %
            COFFEE_MACHINE_EVENT_CAPACITY);
        if (ring->lost != UINT32_MAX) ++ring->lost;
    } else {
        ++ring->count;
    }
    uint8_t index = (uint8_t)((ring->head + ring->count - 1U) %
        COFFEE_MACHINE_EVENT_CAPACITY);
    ring->records[index] = value;
    return true;
}

bool coffee_machine_event_ring_read(
    const coffee_machine_event_ring_t *ring, uint32_t after_sequence,
    uint8_t limit, coffee_machine_event_batch_t *batch) {
    if (ring == NULL || batch == NULL ||
        limit > COFFEE_MACHINE_EVENT_BATCH_MAX) {
        return false;
    }
    memset(batch, 0, sizeof(*batch));
    batch->newest_sequence = ring->sequence;
    if (ring->count == 0) return true;
    uint32_t oldest_sequence = ring->records[ring->head].sequence;
    uint64_t next_expected = (uint64_t)after_sequence + 1U;
    if (next_expected < oldest_sequence) {
        uint64_t lost = (uint64_t)oldest_sequence - next_expected;
        batch->lost = lost > UINT32_MAX ? UINT32_MAX : (uint32_t)lost;
        after_sequence = oldest_sequence - 1U;
    }
    for (unsigned i = 0; i < ring->count && batch->count < limit; i++) {
        uint8_t index = (uint8_t)((ring->head + i) %
            COFFEE_MACHINE_EVENT_CAPACITY);
        const coffee_machine_event_t *event = &ring->records[index];
        if (event->sequence <= after_sequence) continue;
        batch->records[batch->count++] = *event;
    }
    return true;
}

static bool append_timing_json(char *line, size_t capacity, size_t *offset,
                               const char *name, uint8_t timing_flag,
                               const coffee_capture_record_t *record,
                               uint64_t value) {
    int prefix = (int)coffee_text_join(line + *offset, capacity - *offset,
                                      ",\"", name, "\":");
    if (prefix < 0 || (size_t)prefix >= capacity - *offset) return false;
    *offset += (size_t)prefix;
    if ((record->timing_flags & timing_flag) == 0) {
        if (capacity - *offset < 5) return false;
        memcpy(line + *offset, "null", 4);
        *offset += 4;
        return true;
    }
    int written = (int)coffee_text_u64(line + *offset, capacity - *offset, value, 0);
    if (written < 0 || (size_t)written >= capacity - *offset) return false;
    *offset += (size_t)written;
    return true;
}

size_t coffee_capture_record_jsonl(const coffee_capture_record_t *record,
                                   const char *runtime_id,
                                   const char *profile_revision,
                                   const char *firmware_revision,
                                   const char *transport_revision,
                                   char *line, size_t capacity) {
    if (record == NULL || line == NULL || capacity == 0 ||
        runtime_id == NULL || profile_revision == NULL ||
        firmware_revision == NULL || transport_revision == NULL ||
        record->length == 0 || record->length > COFFEE_TRANSPORT_CHUNK_BYTES ||
        record->direction > COFFEE_DIR_GICAR_TO_LCC ||
        record->origin > COFFEE_ORIGIN_CONTROL ||
        record->length > COFFEE_TRANSPORT_CHUNK_BYTES ||
        record->output_length > COFFEE_TRANSPORT_CHUNK_BYTES) {
        return 0;
    }
    const char *source = record->direction == COFFEE_DIR_LCC_TO_GICAR ? "lcc" : "gicar";
    const char *direction = record->direction == COFFEE_DIR_LCC_TO_GICAR ?
                            "lcc_to_gicar" : "gicar_to_lcc";
    const char *origin = record->origin == COFFEE_ORIGIN_GENERATED ? "generated" : "mirrored";
    uint64_t elapsed = record->rx_read_us != 0 ? record->rx_read_us :
                       record->tx_fifo_enqueued_us;
    coffee_text_t prefix_text = coffee_text_begin(line, capacity);
    coffee_text_append(&prefix_text, "{\"elapsed_us\":");
    coffee_text_unsigned(&prefix_text, (unsigned long long)elapsed, 10, 0, 0);
    coffee_text_append(&prefix_text, ",\"source\":\"");
    coffee_text_append(&prefix_text, source);
    coffee_text_append(&prefix_text, "\",\"hex\":\"");
    int prefix = (int)prefix_text.length;
    if (prefix < 0 || (size_t)prefix >= capacity) {
        return 0;
    }
    size_t offset = (size_t)prefix;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < record->length; ++i) {
        if (offset + 2 >= capacity) {
            return 0;
        }
        line[offset++] = hex[record->bytes[i] >> 4];
        line[offset++] = hex[record->bytes[i] & 15];
    }
    coffee_text_t suffix_text = coffee_text_begin(line + offset, capacity - offset);
    coffee_text_append(&suffix_text, "\",\"clock\":\"esp_timer_since_boot_us\",\"sequence\":");
    coffee_text_unsigned(&suffix_text, (unsigned long)record->sequence, 10, 0, 0);
    coffee_text_append(&suffix_text, ",\"direction\":\"");
    coffee_text_append(&suffix_text, direction);
    coffee_text_append(&suffix_text, "\",\"origin\":\"");
    coffee_text_append(&suffix_text, origin);
    coffee_text_append(&suffix_text, "\",\"flags\":");
    coffee_text_unsigned(&suffix_text, (unsigned)record->flags, 10, 0, 0);
    coffee_text_append(&suffix_text, ",\"length\":");
    coffee_text_unsigned(&suffix_text, (unsigned)record->length, 10, 0, 0);
    coffee_text_append(&suffix_text, ",\"tx_fifo_enqueued\":");
    coffee_text_unsigned(&suffix_text, (unsigned)record->tx_fifo_enqueued, 10, 0, 0);
    coffee_text_append(&suffix_text, ",\"timing_scope\":\"");
    coffee_text_append(&suffix_text, (record->record_type == 1 || record->record_type == 2) ?
            "frame" : "chunk");
    coffee_text_append(&suffix_text, "\",\"timing_valid\":");
    coffee_text_unsigned(&suffix_text, (unsigned)record->timing_flags, 10, 0, 0);
    int suffix = (int)suffix_text.length;
    if (suffix < 0 || (size_t)suffix >= capacity - offset) {
        return 0;
    }
    offset += (size_t)suffix;
    if (!append_timing_json(line, capacity, &offset, "rx_read_us",
            COFFEE_TIMING_RX, record, record->rx_read_us) ||
        !append_timing_json(line, capacity, &offset, "tx_fifo_enqueued_us",
            COFFEE_TIMING_TX_ENQUEUE, record, record->tx_fifo_enqueued_us) ||
        !append_timing_json(line, capacity, &offset, "frame_ready_us",
            COFFEE_TIMING_FRAME_READY, record, record->frame_ready_us) ||
        !append_timing_json(line, capacity, &offset, "rule_processed_us",
            COFFEE_TIMING_RULE_PROCESSED, record, record->rule_processed_us) ||
        !append_timing_json(line, capacity, &offset, "tx_lock_wait_us",
            COFFEE_TIMING_TX_LOCK_WAIT, record, record->tx_lock_wait_us)) {
        return 0;
    }
    coffee_text_t metadata_text = coffee_text_begin(line + offset, capacity - offset);
    coffee_text_append(&metadata_text, ",\"runtime_id\":\"");
    coffee_text_append(&metadata_text, runtime_id);
    coffee_text_append(&metadata_text, "\",\"profile_revision\":\"");
    coffee_text_append(&metadata_text, profile_revision);
    coffee_text_append(&metadata_text, "\",\"firmware_revision\":\"");
    coffee_text_append(&metadata_text, firmware_revision);
    coffee_text_append(&metadata_text, "\",\"transport_revision\":\"");
    coffee_text_append(&metadata_text, transport_revision);
    coffee_text_append(&metadata_text, "\",\"capture_schema_revision\":3");
    int metadata = (int)metadata_text.length;
    if (metadata < 0 || (size_t)metadata >= capacity - offset) {
        return 0;
    }
    offset += (size_t)metadata;
    if (record->origin == COFFEE_ORIGIN_CONTROL) {
        const char *action = "pass";
        switch (record->control_action) {
            case 1: action = "patch"; break;
            case 2: action = "replace"; break;
            case 3: action = "drop"; break;
            default: break;
        }
        coffee_text_t control_prefix_text = coffee_text_begin(line + offset, capacity - offset);
        coffee_text_append(&control_prefix_text, ",\"record_type\":\"control_frame\",\"frame_id\":");
        coffee_text_unsigned(&control_prefix_text, (unsigned long)record->frame_id, 10, 0, 0);
        coffee_text_append(&control_prefix_text, ",\"session_id\":\"");
        coffee_text_append(&control_prefix_text, record->control_session_id);
        coffee_text_append(&control_prefix_text, "\",\"generation\":");
        coffee_text_unsigned(&control_prefix_text, (unsigned long)record->control_generation, 10, 0, 0);
        coffee_text_append(&control_prefix_text, ",\"rule_id\":");
        coffee_text_unsigned(&control_prefix_text, (unsigned long)record->control_rule_id, 10, 0, 0);
        coffee_text_append(&control_prefix_text, ",\"action\":\"");
        coffee_text_append(&control_prefix_text, action);
        coffee_text_append(&control_prefix_text, "\",\"owner_ids\":[");
        int control_prefix = (int)control_prefix_text.length;
        if (control_prefix < 0 || (size_t)control_prefix >= capacity - offset) {
            return 0;
        }
        offset += (size_t)control_prefix;
        uint8_t owner_count = record->control_owner_count >
            COFFEE_CAPTURE_OWNER_CAPACITY ? COFFEE_CAPTURE_OWNER_CAPACITY :
            record->control_owner_count;
        for (uint8_t owner = 0; owner < owner_count; owner++) {
            coffee_text_t owner_entry_text = coffee_text_begin(line + offset, capacity - offset);
            coffee_text_append(&owner_entry_text, owner == 0 ? "" : ",");
            coffee_text_unsigned(&owner_entry_text, (unsigned long)record->control_owner_ids[owner], 10, 0, 0);
            int owner_entry = (int)owner_entry_text.length;
            if (owner_entry < 0 ||
                (size_t)owner_entry >= capacity - offset) return 0;
            offset += (size_t)owner_entry;
        }
        int owners_suffix = coffee_text_copy(line + offset, capacity - offset,
                                "],\"ingress\":{\"hex\":\"");
        if (owners_suffix < 0 ||
            (size_t)owners_suffix >= capacity - offset) return 0;
        offset += (size_t)owners_suffix;
        for (size_t i = 0; i < record->length; i++) {
            if (offset + 2 >= capacity) return 0;
            line[offset++] = hex[record->bytes[i] >> 4];
            line[offset++] = hex[record->bytes[i] & 15];
        }
        coffee_text_t ingress_suffix_text = coffee_text_begin(line + offset, capacity - offset);
        coffee_text_append(&ingress_suffix_text, "\",\"rx_us\":");
        coffee_text_unsigned(&ingress_suffix_text, (unsigned long long)record->rx_read_us, 10, 0, 0);
        coffee_text_append(&ingress_suffix_text, "},\"egress\":");
        int ingress_suffix = (int)ingress_suffix_text.length;
        if (ingress_suffix < 0 ||
            (size_t)ingress_suffix >= capacity - offset) return 0;
        offset += (size_t)ingress_suffix;
        if (record->control_action == 3) {
            int drop_suffix = coffee_text_copy(line + offset, capacity - offset,
                                  "{\"dropped\":true,\"hex\":null,\"length\":0,");
            if (drop_suffix < 0 ||
                (size_t)drop_suffix >= capacity - offset) return 0;
            offset += (size_t)drop_suffix;
        } else {
            int egress_prefix = coffee_text_copy(line + offset, capacity - offset,
                                    "{\"dropped\":false,\"hex\":\"");
            if (egress_prefix < 0 ||
                (size_t)egress_prefix >= capacity - offset) return 0;
            offset += (size_t)egress_prefix;
            for (size_t i = 0; i < record->output_length; i++) {
                if (offset + 2 >= capacity) return 0;
                line[offset++] = hex[record->output_bytes[i] >> 4];
                line[offset++] = hex[record->output_bytes[i] & 15];
            }
            coffee_text_t egress_suffix_text = coffee_text_begin(line + offset, capacity - offset);
            coffee_text_append(&egress_suffix_text, "\",\"length\":");
            coffee_text_unsigned(&egress_suffix_text, (unsigned)record->output_length, 10, 0, 0);
            coffee_text_append(&egress_suffix_text, ",");
            int egress_suffix = (int)egress_suffix_text.length;
            if (egress_suffix < 0 ||
                (size_t)egress_suffix >= capacity - offset) return 0;
            offset += (size_t)egress_suffix;
        }
        coffee_text_t outcome_suffix_text = coffee_text_begin(line + offset, capacity - offset);
        coffee_text_append(&outcome_suffix_text, "\"tx_fifo_enqueued\":");
        coffee_text_unsigned(&outcome_suffix_text, (unsigned)record->tx_fifo_enqueued, 10, 0, 0);
        coffee_text_append(&outcome_suffix_text, ",\"tx_fifo_enqueued_us\":");
        coffee_text_unsigned(&outcome_suffix_text, (unsigned long long)record->tx_fifo_enqueued_us, 10, 0, 0);
        coffee_text_append(&outcome_suffix_text, ",\"flags\":");
        coffee_text_unsigned(&outcome_suffix_text, (unsigned)record->flags, 10, 0, 0);
        coffee_text_append(&outcome_suffix_text, "}}\n");
        int outcome_suffix = (int)outcome_suffix_text.length;
        if (outcome_suffix < 0 ||
            (size_t)outcome_suffix >= capacity - offset) return 0;
        offset += (size_t)outcome_suffix;
        return offset;
    }
    if (record->record_type == 2) {
        coffee_text_t injection_prefix_text = coffee_text_begin(line + offset, capacity - offset);
        coffee_text_append(&injection_prefix_text, ",\"record_type\":\"control_injection\",\"request_id\":");
        coffee_text_unsigned(&injection_prefix_text, (unsigned long)record->control_request_id, 10, 0, 0);
        coffee_text_append(&injection_prefix_text, ",\"session_id\":\"");
        coffee_text_append(&injection_prefix_text, record->control_session_id);
        coffee_text_append(&injection_prefix_text, "\",\"boundary_frame_id\":");
        coffee_text_unsigned(&injection_prefix_text, (unsigned long)record->frame_id, 10, 0, 0);
        coffee_text_append(&injection_prefix_text, ",\"generation\":");
        coffee_text_unsigned(&injection_prefix_text, (unsigned long)record->control_generation, 10, 0, 0);
        coffee_text_append(&injection_prefix_text, ",\"egress\":{\"hex\":\"");
        int injection_prefix = (int)injection_prefix_text.length;
        if (injection_prefix < 0 ||
            (size_t)injection_prefix >= capacity - offset) return 0;
        offset += (size_t)injection_prefix;
        for (size_t i = 0; i < record->output_length; i++) {
            if (offset + 2 >= capacity) return 0;
            line[offset++] = hex[record->output_bytes[i] >> 4];
            line[offset++] = hex[record->output_bytes[i] & 15];
        }
        coffee_text_t injection_suffix_text = coffee_text_begin(line + offset, capacity - offset);
        coffee_text_append(&injection_suffix_text, "\",\"length\":");
        coffee_text_unsigned(&injection_suffix_text, (unsigned)record->output_length, 10, 0, 0);
        coffee_text_append(&injection_suffix_text, ",\"tx_fifo_enqueued\":");
        coffee_text_unsigned(&injection_suffix_text, (unsigned)record->tx_fifo_enqueued, 10, 0, 0);
        coffee_text_append(&injection_suffix_text, ",\"tx_fifo_enqueued_us\":");
        coffee_text_unsigned(&injection_suffix_text, (unsigned long long)record->tx_fifo_enqueued_us, 10, 0, 0);
        coffee_text_append(&injection_suffix_text, ",\"flags\":");
        coffee_text_unsigned(&injection_suffix_text, (unsigned)record->flags, 10, 0, 0);
        coffee_text_append(&injection_suffix_text, "}}\n");
        int injection_suffix = (int)injection_suffix_text.length;
        if (injection_suffix < 0 ||
            (size_t)injection_suffix >= capacity - offset) return 0;
        offset += (size_t)injection_suffix;
        return offset;
    }
    if (offset + 2 >= capacity) return 0;
    line[offset++] = '}';
    line[offset++] = '\n';
    line[offset] = '\0';
    return offset;
}

bool coffee_owner_claim_mask(uint32_t current_mask, uint32_t occupied_mask,
                             uint32_t requested_mask, uint32_t allowed_mask,
                             uint32_t *new_mask) {
    if (new_mask == NULL || requested_mask == 0 ||
        requested_mask != allowed_mask ||
        (current_mask & requested_mask) != 0 ||
        (occupied_mask & requested_mask) != 0) {
        return false;
    }
    *new_mask = current_mask | requested_mask;
    return true;
}

bool coffee_validate_uart_pair(const coffee_uart_config_t ports[2],
                               uint64_t allowed_gpio_mask,
                               uint32_t minimum_baudrate,
                               uint32_t maximum_baudrate) {
    if (ports == NULL || ports[0].id != 0 || ports[1].id != 1 ||
        minimum_baudrate == 0 || minimum_baudrate > maximum_baudrate) {
        return false;
    }
    const int pins[] = {ports[0].rx, ports[0].tx, ports[1].rx, ports[1].tx};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        if (pins[i] < 0 || pins[i] >= 64 ||
            (allowed_gpio_mask & (UINT64_C(1) << pins[i])) == 0) {
            return false;
        }
        for (size_t j = i + 1; j < sizeof(pins) / sizeof(pins[0]); j++) {
            if (pins[i] == pins[j]) {
                return false;
            }
        }
    }
    for (size_t i = 0; i < 2; i++) {
        const coffee_uart_config_t *port = &ports[i];
        if (port->baudrate < (int)minimum_baudrate ||
            port->baudrate > (int)maximum_baudrate ||
            port->bits < 5 || port->bits > 8 ||
            (port->parity != -1 && port->parity != 0 && port->parity != 1) ||
            (port->stop != 1 && port->stop != 2)) {
            return false;
        }
    }
    return true;
}

bool coffee_validate_egress_bytes(coffee_direction_t direction,
                                  const uint8_t *bytes, size_t length) {
    return (direction == COFFEE_DIR_LCC_TO_GICAR ||
            direction == COFFEE_DIR_GICAR_TO_LCC) &&
        bytes != NULL && length != 0 &&
        length <= COFFEE_TRANSPORT_CHUNK_BYTES;
}

static void generated_admission_release_pending(
    coffee_generated_admission_t *admission,
    coffee_direction_t direction) {
    if (admission == NULL ||
        (direction != COFFEE_DIR_LCC_TO_GICAR &&
         direction != COFFEE_DIR_GICAR_TO_LCC)) return;
    if (admission->pending_total != 0 &&
        admission->pending_by_direction[direction] != 0) {
        admission->pending_total--;
        admission->pending_by_direction[direction]--;
    }
}

bool coffee_generated_admission_reserve(
    coffee_generated_admission_t *admission, coffee_direction_t direction,
    uint8_t limit) {
    if (admission == NULL ||
        (direction != COFFEE_DIR_LCC_TO_GICAR &&
         direction != COFFEE_DIR_GICAR_TO_LCC) ||
        limit == 0 || admission->pending_total >= limit ||
        admission->pending_by_direction[direction] >= limit ||
        admission->submitters[direction] == UINT8_MAX) {
        return false;
    }
    unsigned per_direction_total = 0;
    for (unsigned i = 0; i < COFFEE_TRANSPORT_PORTS; i++) {
        per_direction_total += admission->pending_by_direction[i];
    }
    if (per_direction_total != admission->pending_total) return false;
    admission->pending_total++;
    admission->pending_by_direction[direction]++;
    admission->submitters[direction]++;
    return true;
}

void coffee_generated_admission_submission_complete(
    coffee_generated_admission_t *admission, coffee_direction_t direction,
    bool queue_send_succeeded) {
    if (admission == NULL ||
        (direction != COFFEE_DIR_LCC_TO_GICAR &&
         direction != COFFEE_DIR_GICAR_TO_LCC)) return;
    if (admission->submitters[direction] != 0) {
        admission->submitters[direction]--;
    }
    if (!queue_send_succeeded) {
        generated_admission_release_pending(admission, direction);
    }
}

void coffee_generated_admission_dequeued(
    coffee_generated_admission_t *admission, coffee_direction_t direction) {
    generated_admission_release_pending(admission, direction);
}

static bool is_hex_revision(const char *revision) {
    if (revision == NULL || strlen(revision) != 64) {
        return false;
    }
    for (size_t i = 0; i < 64; i++) {
        char c = revision[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

bool coffee_profile_revision_matches(const char *actual,
                                     const char *expected) {
    return is_hex_revision(actual) && is_hex_revision(expected) &&
        strcmp(actual, expected) == 0;
}

coffee_forward_result_t coffee_forward_chunk(
    const uint8_t *bytes, size_t length, uint32_t max_wait_steps,
    coffee_tx_write_some_fn write_some, coffee_tx_abort_fn should_abort,
    coffee_tx_pause_fn pause, void *context, size_t *enqueued) {
    size_t offset = 0;
    uint32_t wait_steps = 0;

    if (enqueued != NULL) {
        *enqueued = 0;
    }
    if ((bytes == NULL && length != 0) || write_some == NULL ||
        should_abort == NULL || pause == NULL) {
        return COFFEE_FORWARD_INVALID_WRITE;
    }

    while (offset < length) {
        if (should_abort(context)) {
            if (enqueued != NULL) {
                *enqueued = offset;
            }
            return COFFEE_FORWARD_CANCELLED;
        }

        int written = write_some(context, bytes + offset, length - offset);
        if (written < 0) {
            if (enqueued != NULL) {
                *enqueued = offset;
            }
            return COFFEE_FORWARD_IO_ERROR;
        }
        if ((size_t)written > length - offset) {
            if (enqueued != NULL) {
                *enqueued = offset;
            }
            return COFFEE_FORWARD_INVALID_WRITE;
        }
        if (written == 0) {
            if (wait_steps >= max_wait_steps) {
                if (enqueued != NULL) {
                    *enqueued = offset;
                }
                return COFFEE_FORWARD_STALLED;
            }
            wait_steps++;
            pause(context);
            continue;
        }

        offset += (size_t)written;
    }

    if (enqueued != NULL) {
        *enqueued = offset;
    }
    return COFFEE_FORWARD_COMPLETE;
}

coffee_forward_result_t coffee_forward_serialized_chunk(
    coffee_direction_t direction, const uint8_t *bytes, size_t length,
    uint32_t lock_wait_steps,
    uint32_t tx_wait_steps, coffee_tx_lock_fn lock,
    coffee_tx_unlock_fn unlock, coffee_tx_write_some_fn write_some,
    coffee_tx_abort_fn should_abort, coffee_tx_pause_fn pause,
    coffee_tx_finish_fn finish, void *context, size_t *enqueued) {
    if (enqueued != NULL) {
        *enqueued = 0;
    }
    if (!coffee_validate_egress_bytes(direction, bytes, length) ||
        lock == NULL || unlock == NULL || write_some == NULL ||
        should_abort == NULL || pause == NULL || finish == NULL) {
        return COFFEE_FORWARD_INVALID_WRITE;
    }
    if (!lock(context, lock_wait_steps)) {
        return COFFEE_FORWARD_LOCK_TIMEOUT;
    }

    coffee_forward_result_t result = coffee_forward_chunk(
        bytes, length, tx_wait_steps, write_some, should_abort, pause,
        context, enqueued);
    finish(context, result, enqueued == NULL ? 0 : *enqueued);
    unlock(context);
    return result;
}

void coffee_lifecycle_init(coffee_lifecycle_t *lifecycle) {
    if (lifecycle != NULL) {
        memset(lifecycle, 0, sizeof(*lifecycle));
        lifecycle->state = COFFEE_STATE_STOPPED;
        lifecycle->tx_drain_complete = true;
    }
}

int coffee_reservation_preclaim(coffee_reservation_t *reservation,
                                coffee_reservation_claim_fn claim,
                                void *context) {
    if (reservation == NULL || claim == NULL ||
        reservation->state != COFFEE_RESERVATION_NONE) {
        return COFFEE_ERR_BUSY;
    }
    if (!claim(context)) {
        return COFFEE_ERR_BUSY;
    }
    reservation->state = COFFEE_RESERVATION_PRECLAIMED;
    return COFFEE_OK;
}

bool coffee_reservation_transfer_to_lifecycle(
    coffee_reservation_t *reservation) {
    if (reservation == NULL ||
        reservation->state != COFFEE_RESERVATION_PRECLAIMED) {
        return false;
    }
    reservation->state = COFFEE_RESERVATION_LIFECYCLE;
    return true;
}

void coffee_reservation_release(coffee_reservation_t *reservation,
                                coffee_reservation_release_fn release,
                                void *context) {
    if (reservation == NULL ||
        reservation->state == COFFEE_RESERVATION_NONE) {
        return;
    }
    reservation->state = COFFEE_RESERVATION_NONE;
    if (release != NULL) {
        release(context);
    }
}

void coffee_lifecycle_fault(coffee_lifecycle_t *lifecycle,
                            coffee_error_t error) {
    if (lifecycle == NULL) {
        return;
    }
    lifecycle->fault_latched = true;
    lifecycle->state = COFFEE_STATE_FAULT;
    lifecycle->last_error = error;
}

static bool ops_valid(const coffee_lifecycle_ops_t *ops) {
    return ops != NULL && ops->reserve_both != NULL &&
           ops->install_port != NULL && ops->create_worker != NULL &&
           ops->request_stop != NULL && ops->join_worker != NULL &&
           ops->drain_tx != NULL && ops->delete_driver != NULL &&
           ops->release_both != NULL;
}

static int cleanup(coffee_lifecycle_t *lifecycle,
                   const coffee_lifecycle_ops_t *ops, void *context,
                   uint32_t worker_timeout_ms, uint32_t tx_drain_timeout_ms,
                   int original_error) {
    if (lifecycle->worker_mask != 0) {
        ops->request_stop(context);
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             direction++) {
            uint8_t bit = (uint8_t)(1U << direction);
            if ((lifecycle->worker_mask & bit) == 0) {
                continue;
            }
            if (ops->join_worker(context, direction, worker_timeout_ms) != 0) {
                coffee_lifecycle_fault(lifecycle, COFFEE_ERR_WORKER_STOP);
                return COFFEE_ERR_WORKER_STOP;
            }
            lifecycle->worker_mask &= (uint8_t)~bit;
        }
    }

    for (unsigned port = 0; port < COFFEE_TRANSPORT_PORTS; port++) {
        uint8_t bit = (uint8_t)(1U << port);
        if ((lifecycle->installed_mask & bit) == 0) {
            continue;
        }
        if (ops->drain_tx(context, port, tx_drain_timeout_ms) != 0) {
            lifecycle->tx_drain_complete = false;
            lifecycle->tx_wire_completion_unknown = true;
            if (lifecycle->last_error == COFFEE_OK) {
                lifecycle->last_error = COFFEE_ERR_TX_DRAIN;
            }
        }
        if (ops->delete_driver(context, port) != 0) {
            coffee_lifecycle_fault(lifecycle, COFFEE_ERR_DRIVER_DELETE);
            return COFFEE_ERR_DRIVER_DELETE;
        }
        lifecycle->installed_mask &= (uint8_t)~bit;
    }

    if (lifecycle->reserved) {
        ops->release_both(context);
        lifecycle->reserved = false;
    }

    if (!lifecycle->fault_latched) {
        lifecycle->state = COFFEE_STATE_STOPPED;
    } else {
        lifecycle->state = COFFEE_STATE_FAULT;
    }
    if (original_error != COFFEE_OK) {
        return original_error;
    }
    return lifecycle->tx_drain_complete ? COFFEE_OK : COFFEE_ERR_TX_DRAIN;
}

int coffee_lifecycle_start(coffee_lifecycle_t *lifecycle,
                           const coffee_lifecycle_ops_t *ops, void *context,
                           const void *port_configs[COFFEE_TRANSPORT_PORTS]) {
    if (lifecycle == NULL || !ops_valid(ops) || port_configs == NULL) {
        return COFFEE_ERR_BUSY;
    }
    if ((lifecycle->state != COFFEE_STATE_STOPPED &&
         lifecycle->state != COFFEE_STATE_FAULT) || lifecycle->reserved ||
        lifecycle->installed_mask != 0 || lifecycle->worker_mask != 0) {
        return COFFEE_ERR_BUSY;
    }

    lifecycle->state = COFFEE_STATE_STARTING;
    lifecycle->fault_latched = false;
    lifecycle->last_error = COFFEE_OK;
    lifecycle->tx_drain_complete = true;
    lifecycle->tx_wire_completion_unknown = false;
    lifecycle->abandoned_bytes = 0;

    if (ops->reserve_both(context) != 0) {
        lifecycle->state = COFFEE_STATE_STOPPED;
        lifecycle->last_error = COFFEE_ERR_BUSY;
        return COFFEE_ERR_BUSY;
    }
    lifecycle->reserved = true;

    for (unsigned port = 0; port < COFFEE_TRANSPORT_PORTS; port++) {
        int install_result = ops->install_port(context, port,
                                               port_configs[port]);
        if (install_result == COFFEE_INSTALL_PARTIAL) {
            lifecycle->installed_mask |= (uint8_t)(1U << port);
            lifecycle->last_error = COFFEE_ERR_INSTALL;
            return cleanup(lifecycle, ops, context, 2500, 500,
                           COFFEE_ERR_INSTALL);
        }
        if (install_result != 0) {
            lifecycle->last_error = COFFEE_ERR_INSTALL;
            return cleanup(lifecycle, ops, context, 2500, 500,
                           COFFEE_ERR_INSTALL);
        }
        lifecycle->installed_mask |= (uint8_t)(1U << port);
    }

    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (ops->create_worker(context, direction) != 0) {
            lifecycle->last_error = COFFEE_ERR_WORKER_CREATE;
            return cleanup(lifecycle, ops, context, 2500, 500,
                           COFFEE_ERR_WORKER_CREATE);
        }
        lifecycle->worker_mask |= (uint8_t)(1U << direction);
    }

    lifecycle->state = COFFEE_STATE_RUNNING;
    return COFFEE_OK;
}

int coffee_lifecycle_start_with_snapshot(
    coffee_lifecycle_t *lifecycle, const coffee_lifecycle_ops_t *ops,
    void *context, const void *port_configs[COFFEE_TRANSPORT_PORTS],
    coffee_lifecycle_publish_fn publish, void *publish_context) {
    if (lifecycle == NULL) {
        return COFFEE_ERR_BUSY;
    }
    coffee_lifecycle_t view = *lifecycle;
    bool admissible = (lifecycle->state == COFFEE_STATE_STOPPED ||
                       lifecycle->state == COFFEE_STATE_FAULT) &&
        !lifecycle->reserved && lifecycle->installed_mask == 0 &&
        lifecycle->worker_mask == 0;
    if (admissible) {
        view.state = COFFEE_STATE_STARTING;
    }
    if (publish != NULL) {
        publish(publish_context, &view);
    }
    int result = coffee_lifecycle_start(lifecycle, ops, context, port_configs);
    if (publish != NULL) {
        publish(publish_context, lifecycle);
    }
    return result;
}

int coffee_lifecycle_stop(coffee_lifecycle_t *lifecycle,
                          const coffee_lifecycle_ops_t *ops, void *context,
                          uint32_t worker_timeout_ms,
                          uint32_t tx_drain_timeout_ms) {
    if (lifecycle == NULL || !ops_valid(ops)) {
        return COFFEE_ERR_BUSY;
    }
    if (!lifecycle->reserved && lifecycle->installed_mask == 0 &&
        lifecycle->worker_mask == 0) {
        return COFFEE_OK;
    }
    lifecycle->state = COFFEE_STATE_STOPPING;
    return cleanup(lifecycle, ops, context, worker_timeout_ms,
                   tx_drain_timeout_ms, COFFEE_OK);
}
