
bool parse_gicar(TelemetryState *state, const coffee_rx_frame_t &frame, uint64_t at) {
    if (state->capture_record != nullptr) {
        machine_event_push_frame(frame.bytes, COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH,
                                 frame.first_us, state->capture_record);
    }
    const float sensor = frame.sensor;
    if (!isfinite(sensor)) return false;
    if (begin_stale_gap(state, at)) reset_machine_activity_after_gap(state);
    observe_steam_button(state, frame.steam, at);
    coffee_cycle_gicar(&state->cycle, &state->brew_input,
        &state->shot_recorder, &frame, at, &state->meter.view());
    return true;
}

void feed_gicar(TelemetryState *state, const uint8_t *bytes, size_t length,
                uint64_t at) {
    if (at < state->meter.view().steam_rearm_after_us) {
        state->frames.discard();
        return;
    }
    if (begin_stale_gap(state, at)) reset_machine_activity_after_gap(state);
    while (length != 0) {
        const auto &frame = state->frames.next(COFFEE_RX_GICAR, bytes, length, at);
        if (!frame.ready) break;
        bytes += frame.used;
        length -= frame.used;
        parse_gicar(state, frame, at);
    }
}
