

bool parse_gicar(TelemetryState *state, const uint8_t *frame, uint64_t at) {
    if (!coffee_builtin_frame_validate(
            COFFEE_BUILTIN_FRAME_GICAR_REPLY, frame,
            COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH)) {
        return false;
    }
    if (state->machine_event_callback != nullptr &&
        state->capture_record != nullptr) {
        state->machine_event_callback(
            frame, COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH,
            state->gicar_times[0], state->capture_record);
    }
    int adc = adc_value(frame + 8);
    float sensor = sensor_temperature(adc);
    if (!isfinite(sensor)) {
        return false;
    }
    if (begin_stale_gap(state, at)) {
        state->lcc_length = 0;
        reset_machine_activity_after_gap(state);
    }
    // Only checksum-, header-, and ADC-qualified frames reach the toggle edge.
    observe_steam_button(state,
        coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON,
                                      frame) != 0, at);
    state->sensor_c = sensor;
    state->brew_input.last_gicar_rx_us = at;
    state->brew_input.sensor_rx_us = at;
    state->brew_input.gicar_known = 1;
    state->brew_input.brew_button_rx_us = at;
    state->brew_input.steam_button_rx_us = at;
    state->brew_input.hot_water_button_rx_us = at;
    state->brew_input.steam_button = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON, frame) != 0;
    state->brew_input.hot_water_button = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON, frame) != 0;
    if (at > state->last_frame_us) state->last_frame_us = at;
    state->stale_gap_active = false;
    if (!state->powered) {
        state->powered = true;
        state->powered_at_us = at;
        state->brew_input_active = -1;
    }
    const bool pressed = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, frame) != 0;
    const bool hot_water_pressed = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON, frame) != 0;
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
        state->shot_started_us == 0 && !state->steam_mode &&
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
        state->steam_mode_known, state->steam_mode);
    const float display_temperature = sensor - sample_profile.display_offset_c;
    state->shot_display_temperature_c = display_temperature;
    state->shot_display_offset_c = sample_profile.display_offset_c;
    ++state->sequence;
    return true;
}

void feed_gicar(TelemetryState *state, const uint8_t *bytes, size_t length,
                uint64_t at) {
    const coffee_builtin_frame_descriptor_t *frame_descriptor =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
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
        if (state->gicar_length == sizeof(state->gicar_buffer)) {
            memmove(state->gicar_buffer, state->gicar_buffer + 1,
                    --state->gicar_length);
            memmove(state->gicar_times, state->gicar_times + 1,
                    state->gicar_length * sizeof(state->gicar_times[0]));
        }
        state->gicar_buffer[state->gicar_length] = bytes[i];
        state->gicar_times[state->gicar_length++] = at;
        for (;;) {
            while (state->gicar_length != 0 &&
                   state->gicar_buffer[0] != frame_descriptor->header) {
                memmove(state->gicar_buffer, state->gicar_buffer + 1,
                        --state->gicar_length);
                memmove(state->gicar_times, state->gicar_times + 1,
                        state->gicar_length * sizeof(state->gicar_times[0]));
            }
            if (state->gicar_length < frame_length) {
                break;
            }
            bool parsed = parse_gicar(state, state->gicar_buffer,
                                      state->gicar_times[frame_length - 1]);
            if (!parsed) {
                bool protocol_valid = coffee_builtin_frame_validate(
                    COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                    state->gicar_buffer, frame_length);
                bool telemetry_invalid = protocol_valid &&
                    !isfinite(sensor_temperature(
                        adc_value(state->gicar_buffer + 8)));
                parsed = telemetry_invalid;
            }
            if (parsed) {
                memmove(state->gicar_buffer,
                        state->gicar_buffer + frame_length,
                        state->gicar_length - frame_length);
                state->gicar_length -= frame_length;
                memmove(state->gicar_times,
                        state->gicar_times + frame_length,
                        state->gicar_length * sizeof(state->gicar_times[0]));
            } else {
                memmove(state->gicar_buffer, state->gicar_buffer + 1,
                        --state->gicar_length);
                memmove(state->gicar_times, state->gicar_times + 1,
                        state->gicar_length * sizeof(state->gicar_times[0]));
            }
        }
    }
}
