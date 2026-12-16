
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
    if (!state->powered) {
        state->powered = true;
        state->powered_at_us = at;
        state->brew_input_active = -1;
    }
    const bool pressed = frame.brew;
    const bool hot_water_pressed = frame.water;
    const bool brew_rise = state->brew_input_active == 0 && pressed;
    bool hot_water_rise = false;
    if (!state->cleaning.hot_water_level_known) {
        state->cleaning.hot_water_level_known = 1;
        state->cleaning.hot_water_pressed = hot_water_pressed ? 1U : 0U;
    } else {
        hot_water_rise = !state->cleaning.hot_water_pressed &&
            hot_water_pressed;
        state->cleaning.hot_water_pressed = hot_water_pressed ? 1U : 0U;
    }
    state->brew_input.brew_button = pressed ? 1U : 0U;
    if (brew_rise) {
        state->brew_input.brew_rise_rx_us = at;
    }
    if (!pressed) {
        // A later water press cannot turn a released brew tap into cleaning.
        state->cleaning.brew_rise_us = 0;
    }
    state->brew_input_active = pressed ? 1 : 0;

    if (state->cleaning.active) {
        if (!pressed && !hot_water_pressed)
            state->shot_recorder.qualified_cycle(at,
                state->shot_display_temperature_c,
                state->shot_display_offset_c, false);
        state->brew_input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
        state->brew_input.timer_known = 1;
        return true;
    }

    const bool brew_starts_machine_cycle = brew_rise &&
        state->shot_started_us == 0;
    if (telemetry_observe_cleaning_edges(state, brew_rise, hot_water_rise,
            brew_starts_machine_cycle, at))
        return true;
    coffee_brew_gesture_observe(&state->brew_input, pressed, brew_rise,
        state->shot_started_us == 0 && !state->meter.view().steam_mode &&
            !state->brew_input.steam_button && !hot_water_pressed, at);
    if (hot_water_rise)
        state->shot_recorder.native_close_thermal_recovery(at,
            COFFEE_SHOT_THERMAL_CLOSE_WATER);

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
    state->shot_display_temperature_c = display_temperature;
    state->shot_display_offset_c = sample_profile.display_offset_c;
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
