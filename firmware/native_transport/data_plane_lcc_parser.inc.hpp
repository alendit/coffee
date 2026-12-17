// A stock Brew edge can outlive the operation without a recorder or a
// matching stop edge. Only an unowned timer can be reconciled here.
static void observe_stock_idle(TelemetryState *state, const uint8_t *frame,
                               uint64_t at) {
    auto &since = state->stock_idle_since_us;
    if (state->native_shot_id[0] || state->shot_recorder.active() ||
        state->shot_recorder.tail_active() || state->cleaning->active || state->meter.view().steam_mode) {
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

void parse_lcc(TelemetryState *state, const coffee_rx_frame_t &frame, uint64_t at) {
    if (state->shot_started_us && !state->native_shot_timer_owned)
        observe_stock_idle(state, frame.bytes, at);
    if (state->capture_record != nullptr) {
        machine_event_push_frame(frame.bytes, COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH,
                                 frame.first_us, state->capture_record);
    }
    auto &input = state->brew_input;
    input.last_lcc_rx_us = at;
    input.lcc_known = 1;
    input.pump = input.original_pump = frame.pump;
    input.valve = input.original_valve = frame.valve;
    input.pump_rx_us = input.valve_rx_us = at;
    input.original_lcc_known = 1;
    input.original_lcc_rx_us = at;
    observe_lcc_pump_command(state, frame.pump, at);
    heater_add(state, at, frame.heater);
}

void feed_lcc(TelemetryState *state, const uint8_t *bytes, size_t length,
                uint64_t at) {
    if (at < state->meter.view().steam_rearm_after_us) {
        state->frames.discard();
        return;
    }
    if (begin_stale_gap(state, at)) reset_machine_activity_after_gap(state);
    while (length != 0) {
        const auto &frame = state->frames.next(COFFEE_RX_LCC, bytes, length, at);
        if (frame.rejected) state->stock_idle_since_us = 0;
        if (!frame.ready) break;
        bytes += frame.used;
        length -= frame.used;
        parse_lcc(state, frame, at);
    }
}
