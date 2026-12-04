

void feed_gicar_egress(TelemetryState *state, const uint8_t *bytes,
                       size_t length, uint64_t at) {
    const coffee_builtin_frame_descriptor_t *frame_descriptor =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    if (bytes == nullptr || length == 0 || frame_descriptor == nullptr) {
        telemetry_gicar_egress_gap(state, at);
        return;
    }
    const size_t frame_length = frame_descriptor->length;
    for (size_t i = 0; i < length; ++i) {
        const uint8_t byte = bytes[i];
        if (state->gicar_egress_length == 0 &&
            byte != frame_descriptor->header) {
            telemetry_gicar_egress_gap(state, at);
            continue;
        }
        state->gicar_egress_buffer[state->gicar_egress_length++] = byte;
        if (state->gicar_egress_length < frame_length) continue;
        if (!coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                state->gicar_egress_buffer, frame_length)) {
            telemetry_gicar_egress_gap(state, at);
            continue;
        }
        (void)telemetry_observe_gicar_egress(state,
            state->gicar_egress_buffer, at);
        state->gicar_egress_length = 0;
    }
}

void process_gicar_egress_record(TelemetryState *state,
                                 const coffee_capture_record_t &record) {
    if (record.direction != COFFEE_DIR_GICAR_TO_LCC) return;
    const uint8_t *bytes = nullptr;
    size_t length = 0;
    if (record.record_type == 1 || record.record_type == 2) {
        bytes = record.output_bytes;
        length = record.output_length;
    } else if (record.record_type == 0 &&
               (record.origin == COFFEE_ORIGIN_MIRRORED ||
                record.origin == COFFEE_ORIGIN_GENERATED) &&
               record.output_length == 0) {
        bytes = record.bytes;
        length = record.length;
    }
    const uint64_t at = record.tx_fifo_enqueued_us != 0 ?
        record.tx_fifo_enqueued_us : (record.rx_read_us != 0 ?
            record.rx_read_us : now_us());
    if (record.rx_read_us == 0 && begin_stale_gap(state, at)) {
        state->gicar_length = 0;
        state->lcc_length = 0;
        reset_machine_activity_after_gap(state);
    }
    if (bytes == nullptr || length == 0 ||
        length > COFFEE_TRANSPORT_CHUNK_BYTES ||
        record.flags != COFFEE_CAPTURE_COMPLETE || at == 0 ||
        (record.timing_flags & COFFEE_TIMING_TX_ENQUEUE) == 0 ||
        record.tx_fifo_enqueued != length ||
        record.tx_fifo_enqueued_us == 0) {
        telemetry_gicar_egress_gap(state, at);
        return;
    }
    feed_gicar_egress(state, bytes, length, record.tx_fifo_enqueued_us);
}