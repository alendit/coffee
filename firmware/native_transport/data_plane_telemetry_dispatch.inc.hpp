

void process_telemetry_record(TelemetryState *state,
                              const coffee_capture_record_t &record) {
    coffee_capture_turn_t turn = {};
    if (state->cycle->cleaning.active || record.rx_read_us == 0) turn.now_us = now_us();
    coffee_telemetry_route(&state->cycle, &state->brew_input,
        &state->shot_recorder, &record, &turn);
    if (turn.stop_gap) telemetry_mark_stop_input_gap(state, now_us());
    if (turn.gap) telemetry_gicar_egress_gap(state, now_us());
    if (turn.attach) state->capture_record = &record;
    if (turn.gicar) {
        feed_gicar(state, record.bytes, record.length, turn.at_us);
    }
    if (turn.egress) process_gicar_egress_record(state, record);
    if (turn.lcc) {
        if (turn.finished) state->frames.discard();
        feed_lcc(state, turn.use_output ? record.output_bytes : record.bytes,
                 record.length, turn.at_us);
        if (turn.original) {
            state->brew_input.original_lcc_known = 1;
            state->brew_input.original_pump = turn.pump;
            state->brew_input.original_valve = turn.valve;
            state->brew_input.original_lcc_rx_us = turn.at_us;
        }
    }
    if (turn.attach) state->capture_record = nullptr;
}

void process_brew_lifecycle_input(
    TelemetryState *state, const TelemetryBrewLifecycleInput &lifecycle);
bool telemetry_finish_pending_brew_terminal(TelemetryState *state);
void telemetry_recover_brew_recording(TelemetryState *state);

void process_telemetry_input(TelemetryState *state,
                             const TelemetryInput &input) {
    if (input.kind == TELEMETRY_INPUT_CAPTURE) {
        process_telemetry_record(state, input.value.capture);
    } else if (input.kind == TELEMETRY_INPUT_SCALE) {
        s_scale_input.release();
        coffee_cycle_scale(&state->cycle, &state->shot_recorder, &input.value.scale, false);
    } else if (input.kind == TELEMETRY_INPUT_PRESSURE) {
        s_pressure_input.release();
        coffee_cycle_pressure(&state->cycle, &state->shot_recorder, &input.value.pressure, false);
    } else if (input.kind == TELEMETRY_INPUT_BREW_LIFECYCLE) {
        process_brew_lifecycle_input(state, input.value.brew_lifecycle);
    } else if (input.kind == TELEMETRY_INPUT_BREW_PROFILE) {
        const auto &point = input.value.brew_profile;
        coffee_cycle_profile(&state->shot_recorder, point.shot_id, point.at_us, &point.entry);
    }
}
