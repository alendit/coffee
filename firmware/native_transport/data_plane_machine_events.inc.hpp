void machine_event_store(coffee_machine_event_t *event) {
    if (s_machine_event_ring == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    coffee_machine_event_ring_push(s_machine_event_ring, event);
    portEXIT_CRITICAL(&s_lock);
    coffee_data_plane_control_owner_wake();
}

void machine_event_push_gap(uint32_t lost, uint64_t at) {
    if (lost == 0) return;
    coffee_machine_event_t event = {};
    event.kind = COFFEE_MACHINE_EVENT_GAP;
    event.direction = UINT8_MAX;
    event.lost = lost;
    event.rx_us = at;
    machine_event_store(&event);
}

void machine_event_push_frame(const uint8_t *frame, uint8_t length,
                              uint64_t at,
                              const coffee_capture_record_t *record) {
    coffee_machine_event_t event = {};
    event.kind = COFFEE_MACHINE_EVENT_FRAME;
    event.direction = record->direction;
    event.action = record->record_type == 1 ? record->control_action : 0;
    event.capture_flags = record->flags;
    event.length = length;
    if (record->record_type == 1) {
        event.rx_us = record->rx_read_us;
        event.tx_fifo_enqueued_us = record->tx_fifo_enqueued_us;
        event.frame_ready_us = record->frame_ready_us;
        event.rule_processed_us = record->rule_processed_us;
        event.tx_lock_wait_us = record->tx_lock_wait_us;
        event.tx_fifo_enqueued = record->tx_fifo_enqueued;
        event.timing_flags = record->timing_flags;
    } else {
        /* The parser tracks first and final receive-chunk times. A raw TX
         * outcome belongs to a chunk, so it is not assigned to this frame. */
        event.rx_us = at;
        event.frame_ready_us = record->rx_read_us;
        if (event.rx_us != 0) event.timing_flags |= COFFEE_TIMING_RX;
        if (event.frame_ready_us != 0) {
            event.timing_flags |= COFFEE_TIMING_FRAME_READY;
        }
    }
    event.frame_id = record->frame_id;
    memcpy(event.original, frame, length);
    if (record->record_type == 1 && record->length == length) {
        event.output_length = record->output_length >
            COFFEE_TRANSPORT_CHUNK_BYTES ? COFFEE_TRANSPORT_CHUNK_BYTES :
            (uint8_t)record->output_length;
        if (event.output_length != 0) {
            memcpy(event.output, record->output_bytes, event.output_length);
        }
        event.owner_count = record->control_owner_count >
            COFFEE_CAPTURE_OWNER_CAPACITY ? COFFEE_CAPTURE_OWNER_CAPACITY :
            record->control_owner_count;
        memcpy(event.owner_ids, record->control_owner_ids,
               event.owner_count * sizeof(event.owner_ids[0]));
    } else {
        event.output_length = length;
        memcpy(event.output, frame, length);
    }
    machine_event_store(&event);
}
