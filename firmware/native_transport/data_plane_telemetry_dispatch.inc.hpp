

void process_telemetry_record(TelemetryState *state,
                              const coffee_capture_record_t &record) {
    telemetry_note_cleaning_capture(state, record.sequence);
    if (!state->cleaning.active)
        state->shot_recorder.capture_output(record);
    if (record.record_type == 2 ||
        record.origin == COFFEE_ORIGIN_GENERATED) {
        if (state->cleaning.active &&
            record.direction == COFFEE_DIR_LCC_TO_GICAR)
            telemetry_cleaning_lcc_gap(state);
        if (record.direction != COFFEE_DIR_GICAR_TO_LCC) return;
        if (state->stop_input_run_active) {
            if (!coffee_stop_input_sequence_after(
                    record.sequence,
                    state->stop_input_capture_sequence_cutoff)) {
                if (state->cleaning.active &&
                    record.direction == COFFEE_DIR_LCC_TO_GICAR)
                    telemetry_cleaning_lcc_gap(state);
                return;
            }
            if (record.tx_fifo_enqueued_us == 0 ||
                record.tx_fifo_enqueued_us < state->stop_input_admission_us) {
                telemetry_gicar_egress_gap(state, now_us());
                return;
            }
        }
        state->capture_record = &record;
        process_gicar_egress_record(state, record);
        state->capture_record = nullptr;
        return;
    }
    const bool raw_capture = record.origin == COFFEE_ORIGIN_MIRRORED ||
        record.origin == COFFEE_ORIGIN_CONTROL;
    if (!raw_capture && record.record_type != 1) {
        if (state->cleaning.active &&
            record.direction == COFFEE_DIR_LCC_TO_GICAR)
            telemetry_cleaning_lcc_gap(state);
        if (record.direction == COFFEE_DIR_GICAR_TO_LCC)
            process_gicar_egress_record(state, record);
        return;
    }
    if (record.direction != COFFEE_DIR_GICAR_TO_LCC &&
        (!raw_capture || record.length == 0 ||
         record.length > COFFEE_TRANSPORT_CHUNK_BYTES)) {
        if (state->cleaning.active &&
            record.direction == COFFEE_DIR_LCC_TO_GICAR)
            telemetry_cleaning_lcc_gap(state);
        return;
    }
    uint64_t at = record.rx_read_us != 0 ? record.rx_read_us : now_us();
    if (state->stop_input_run_active) {
        if (!coffee_stop_input_sequence_after(
                record.sequence,
                state->stop_input_capture_sequence_cutoff)) {
            if (state->cleaning.active &&
                record.direction == COFFEE_DIR_LCC_TO_GICAR)
                telemetry_cleaning_lcc_gap(state);
            return;
        }
        if (record.rx_read_us == 0) {
            telemetry_mark_stop_input_gap(state, now_us());
            if (record.direction == COFFEE_DIR_GICAR_TO_LCC)
                telemetry_gicar_egress_gap(state, now_us());
            else if (state->cleaning.active)
                telemetry_cleaning_lcc_gap(state);
            return;
        }
        if (record.rx_read_us < state->stop_input_admission_us) {
            if (state->cleaning.active &&
                record.direction == COFFEE_DIR_LCC_TO_GICAR)
                telemetry_cleaning_lcc_gap(state);
            return;
        }
        at = record.rx_read_us;
    }
    state->capture_record = &record;
    if (record.direction == COFFEE_DIR_GICAR_TO_LCC) {
        if (raw_capture && record.length != 0 &&
            record.length <= COFFEE_TRANSPORT_CHUNK_BYTES) {
            state->gicar_bytes += record.length;
            feed_gicar(state, record.bytes, record.length, at);
        }
        process_gicar_egress_record(state, record);
    } else {
        state->lcc_bytes += record.length;
        if (state->cleaning.active) {
            if (!raw_capture || record.flags != COFFEE_CAPTURE_COMPLETE ||
                record.sequence == 0 || record.rx_read_us == 0 ||
                (record.timing_flags & COFFEE_TIMING_RX) == 0) {
                telemetry_cleaning_lcc_gap(state);
            } else {
                feed_lcc_cleaning_original(state, record.bytes,
                                           record.length, record.rx_read_us);
            }
        }
        const uint8_t *lcc = record.output_length == record.length &&
            record.output_length != 0 ? record.output_bytes : record.bytes;
        feed_lcc(state, lcc, record.length, at);
        if (record.record_type == 1 &&
            coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                record.bytes, record.length)) {
            state->brew_input.original_lcc_known = 1;
            state->brew_input.original_pump = coffee_builtin_signal_extract(
                COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, record.bytes) != 0;
            state->brew_input.original_valve = coffee_builtin_signal_extract(
                COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, record.bytes) != 0;
            state->brew_input.original_lcc_rx_us = at;
        }
    }
    state->capture_record = nullptr;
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
        __atomic_sub_fetch(&s_scale_input_depth, 1, __ATOMIC_RELAXED);
        if (state->stop_input_run_active &&
            input.value.scale.received_us < state->stop_input_admission_us)
            return;
        if (state->cleaning.active) {
            if (!state->cleaning.preserve_previous_tail) return;
        }
        state->shot_recorder.scale_event(input.value.scale);
    } else if (input.kind == TELEMETRY_INPUT_PRESSURE) {
        __atomic_sub_fetch(&s_pressure_input_depth, 1, __ATOMIC_RELAXED);
        if (state->cleaning.active &&
            !state->cleaning.preserve_previous_tail) return;
        state->shot_recorder.pressure_event(input.value.pressure);
    } else if (input.kind == TELEMETRY_INPUT_BREW_LIFECYCLE) {
        process_brew_lifecycle_input(state, input.value.brew_lifecycle);
    } else if (input.kind == TELEMETRY_INPUT_BREW_PROFILE) {
        const auto &point = input.value.brew_profile;
        state->shot_recorder.profile_transition(point.shot_id, point.at_us, point.entry);
    }
}
