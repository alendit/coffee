void parse_lcc(TelemetryState *state, const coffee_rx_frame_t &frame, uint64_t at) {
    const auto &clock = state->cycle;
    const uint64_t now = clock->shot_started_us && !clock->native_shot_timer_owned ?
        now_us() : 0;
    coffee_cycle_lcc(&state->cycle, &state->brew_input, &state->shot_recorder,
        state->capture_record, &frame, at, now, state->meter.view().steam_mode);
    if (!frame.ready) return;
    if (state->capture_record != nullptr) {
        machine_event_push_frame(frame.bytes, COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH,
                                 frame.first_us, state->capture_record);
    }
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
        parse_lcc(state, frame, at);
        if (!frame.ready) break;
        bytes += frame.used;
        length -= frame.used;
    }
}
