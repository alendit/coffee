// A stock Brew edge can outlive the operation without a recorder or a
// matching stop edge. Only an unowned timer can be reconciled here.
static void observe_stock_idle(TelemetryState *state, const uint8_t *frame,
                               uint64_t at) {
    auto &since = state->stock_idle_since_us;
    if (state->native_shot_id[0] || state->shot_recorder.active() ||
        state->shot_recorder.tail_active() || state->cleaning.active || state->steam_mode) {
        since = 0;
        return;
    }
    const auto &input = state->brew_input;
    const auto *record = state->capture_record;
    const uint64_t now = now_us();
    const bool released = state->brew_active == 0 && input.gicar_known &&
        !input.brew_button && !input.steam_button && !input.hot_water_button &&
        input.last_gicar_rx_us && input.last_gicar_rx_us <= at &&
        now - input.last_gicar_rx_us <= COFFEE_BREW_MAX_INPUT_AGE_US;
    const bool original = record && record->flags == COFFEE_CAPTURE_COMPLETE &&
        record->rx_read_us == at && (record->timing_flags & COFFEE_TIMING_RX) &&
        (!record->output_length || (record->length == COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH &&
            !memcmp(record->bytes, frame, COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH)));
    // Victoria idle word 00 07 00 (heater bit may vary). A pump pause
    // alone does not establish idle, even if pressure reads zero.
    const bool idle = frame[1] == 0 && (frame[2] & ~0x08U) == 0x07U && frame[3] == 0;
    if (!original || !released || !idle || at > now || at <= input.last_lcc_rx_us) {
        since = 0;
        return;
    }
    if (since < state->shot_started_us || at - input.last_lcc_rx_us > COFFEE_BREW_MAX_INPUT_AGE_US)
        since = at;
    if (at - since > 2000000ULL) {
        state->shot_started_us = 0;
        state->last_shot_ms = 0;
        since = 0;
    }
}

bool parse_lcc(TelemetryState *state, const uint8_t *frame, size_t length,
               uint64_t at) {
    if (!coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                      frame, length)) {
        state->stock_idle_since_us = 0;
        return false;
    }
    if (state->shot_started_us && !state->native_shot_timer_owned)
        observe_stock_idle(state, frame, at);

    if (state->machine_event_callback != nullptr &&
        state->capture_record != nullptr) {
        state->machine_event_callback(
            frame, COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH,
            state->lcc_times[0], state->capture_record);
    }
    state->brew_input.last_lcc_rx_us = at;
    state->brew_input.lcc_known = 1;
    state->brew_input.pump = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, frame) != 0;
    state->brew_input.valve = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, frame) != 0;
    state->brew_input.pump_rx_us = at;
    state->brew_input.valve_rx_us = at;
    state->brew_input.original_lcc_known = 1;
    state->brew_input.original_pump = state->brew_input.pump;
    state->brew_input.original_valve = state->brew_input.valve;
    state->brew_input.original_lcc_rx_us = at;
    observe_lcc_pump_command(state, state->brew_input.pump != 0, at);
    heater_add(state, at,
        coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST,
                                      frame) != 0);
    return true;
}

void feed_lcc(TelemetryState *state, const uint8_t *bytes, size_t length,
              uint64_t at) {
    const coffee_builtin_frame_descriptor_t *frame_descriptor =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    const size_t frame_length = frame_descriptor->length;
    if (at < state->steam_rearm_after_us) {
        state->gicar_length = 0;
        state->lcc_length = 0;
        return;
    }
    if (begin_stale_gap(state, at)) {
        state->gicar_length = 0;
        state->lcc_length = 0;
        reset_machine_activity_after_gap(state);
    }
    for (size_t i = 0; i < length; ++i) {
        if (state->lcc_length == sizeof(state->lcc_buffer)) {
            memmove(state->lcc_buffer, state->lcc_buffer + 1,
                    --state->lcc_length);
            memmove(state->lcc_times, state->lcc_times + 1,
                    state->lcc_length * sizeof(state->lcc_times[0]));
        }
        state->lcc_buffer[state->lcc_length] = bytes[i];
        state->lcc_times[state->lcc_length++] = at;
        for (;;) {
            while (state->lcc_length != 0 &&
                   state->lcc_buffer[0] != frame_descriptor->header) {
                memmove(state->lcc_buffer, state->lcc_buffer + 1,
                        --state->lcc_length);
                memmove(state->lcc_times, state->lcc_times + 1,
                        state->lcc_length * sizeof(state->lcc_times[0]));
            }
            if (state->lcc_length < frame_length) break;
            if (parse_lcc(state, state->lcc_buffer, frame_length, at)) {
                memmove(state->lcc_buffer,
                        state->lcc_buffer + frame_length,
                        state->lcc_length - frame_length);
                state->lcc_length -= frame_length;
                memmove(state->lcc_times,
                        state->lcc_times + frame_length,
                        state->lcc_length * sizeof(state->lcc_times[0]));
            } else {
                memmove(state->lcc_buffer, state->lcc_buffer + 1,
                        --state->lcc_length);
                memmove(state->lcc_times, state->lcc_times + 1,
                        state->lcc_length * sizeof(state->lcc_times[0]));
            }
        }
    }
}
