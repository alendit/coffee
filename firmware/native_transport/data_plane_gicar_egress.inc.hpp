void process_gicar_egress_record(TelemetryState *state,
                                 const coffee_capture_record_t &record) {
    const uint64_t at = record.tx_fifo_enqueued_us != 0 ?
        record.tx_fifo_enqueued_us : (record.rx_read_us != 0 ?
            record.rx_read_us : now_us());
    if (record.rx_read_us == 0 && begin_stale_gap(state, at)) {
        reset_machine_activity_after_gap(state);
    }
    coffee_cycle_egress(&state->cycle, &state->brew_input, &state->shot_recorder, &record, at);
}
