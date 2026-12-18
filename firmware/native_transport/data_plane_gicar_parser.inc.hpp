
bool parse_gicar(TelemetryState *state, const coffee_rx_frame_t &frame, uint64_t at) {
    if (state->capture_record != nullptr) {
        machine_event_push_frame(frame.bytes, COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH,
                                 frame.first_us, state->capture_record);
    }
    const float sensor = frame.sensor;
    if (!isfinite(sensor)) return false;
    if (begin_stale_gap(state, at)) reset_machine_activity_after_gap(state);
    observe_steam_button(state, frame.steam, at);
    state->sensor_c = sensor;
    state->brew_input.last_gicar_rx_us = at;
    state->brew_input.sensor_rx_us = at;
    state->brew_input.gicar_known = 1;
    state->brew_input.brew_button_rx_us = at;
    state->brew_input.steam_button_rx_us = at;
    state->brew_input.hot_water_button_rx_us = at;
    state->brew_input.steam_button = frame.steam;
    state->brew_input.hot_water_button = frame.water;
    if (at > state->last_frame_us) state->last_frame_us = at;
    state->stale_gap_active = false;
    const bool power_on = !state->powered;
    if (power_on) {
        state->powered = true;
        state->powered_at_us = at;
    }
    if (coffee_cleaning_buttons(&state->cycle, &state->brew_input, &state->shot_recorder,
            frame.brew != 0, state->meter.view().steam_mode != 0, power_on)) return true;

    float configured_target_c;
    float steam_target_c;
    portENTER_CRITICAL(&s_lock);
    configured_target_c = s_target_c;
    steam_target_c = s_steam_target_c;
    portEXIT_CRITICAL(&s_lock);
    const TemperatureDisplayProfile sample_profile = temperature_display_profile(
        configured_target_c, steam_target_c,
        state->meter.view().steam_mode_known, state->meter.view().steam_mode);
    const float display_temperature = sensor - sample_profile.display_offset_c;
    coffee_cycle_sample(&state->cycle, display_temperature, sample_profile.display_offset_c);
    ++state->sequence;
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
