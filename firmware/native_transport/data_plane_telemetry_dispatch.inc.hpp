

void process_telemetry_record(TelemetryState *state,
                              const coffee_capture_record_t &record) {
    coffee_capture_turn_t turn = {};
    if (state->cycle->cleaning.active || record.rx_read_us == 0) turn.now_us = now_us();
    turn.admission_us = state->stop_input_admission_us;
    turn.cutoff = state->stop_input_capture_sequence_cutoff;
    turn.run_active = state->stop_input_run_active;
    coffee_telemetry_route(&state->cycle, &state->brew_input,
        &state->shot_recorder, &record, &turn);
    if (turn.stop_gap) telemetry_mark_stop_input_gap(state, now_us());
    if (turn.gap) telemetry_gicar_egress_gap(state, now_us());
    if (turn.attach) state->capture_record = &record;
    if (turn.gicar) {
        state->gicar_bytes += record.length;
        feed_gicar(state, record.bytes, record.length, turn.at_us);
    }
    if (turn.egress) process_gicar_egress_record(state, record);
    if (turn.lcc) {
        state->lcc_bytes += record.length;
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
        if (state->stop_input_run_active &&
            input.value.scale.received_us < state->stop_input_admission_us)
            return;
        if (state->cycle->cleaning.active) {
            if (!state->cycle->cleaning.preserve_previous_tail) return;
        }
        state->shot_recorder.scale_event(input.value.scale);
    } else if (input.kind == TELEMETRY_INPUT_PRESSURE) {
        s_pressure_input.release();
        if (state->cycle->cleaning.active &&
            !state->cycle->cleaning.preserve_previous_tail) return;
        state->shot_recorder.pressure_event(input.value.pressure);
    } else if (input.kind == TELEMETRY_INPUT_BREW_LIFECYCLE) {
        process_brew_lifecycle_input(state, input.value.brew_lifecycle);
    } else if (input.kind == TELEMETRY_INPUT_BREW_PROFILE) {
        const auto &point = input.value.brew_profile;
        state->shot_recorder.profile_transition(point.shot_id, point.at_us, point.entry);
    }
}
