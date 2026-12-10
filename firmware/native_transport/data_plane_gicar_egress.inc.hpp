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
    for (size_t i = 0; i < length; ++i) {
        const auto result = state->gicar_egress.push(bytes[i]);
        if (result == GicarEgressParser::Gap)
            telemetry_gicar_egress_gap(state, at);
        else if (result == GicarEgressParser::Frame)
            telemetry_observe_gicar_egress(state, state->gicar_egress.frame(), at);
    }
}
