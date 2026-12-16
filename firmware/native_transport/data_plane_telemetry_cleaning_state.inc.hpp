

void pump_strength_startup_gate_notify(TelemetryState *state);

void telemetry_reset_cleaning_edges(TelemetryState *state) {
    if (state == nullptr) return;
    state->cleaning.brew_rise_us = 0;
    state->cleaning.hot_water_rise_us = 0;
    state->brew_input.brew_gesture = COFFEE_BREW_GESTURE_NONE;
    state->brew_input.brew_gesture_rx_us = 0;
    state->cleaning.lamps_on_since_us = 0;
    state->cleaning.last_original_lcc_rx_us = 0;
    state->cleaning.last_capture_sequence = 0;
    state->brew_input_active = -1;
    state->cleaning.hot_water_level_known = 0;
    state->cleaning.hot_water_pressed = 0;
    state->cleaning.pump_level_known = 0;
    state->cleaning.previous_pump_on = 0;
    if (state->cleaning.active)
        state->cleaning.flush_count_uncertain = 1;
    state->cleaning.original_lcc_length = 0;
    memset(state->cleaning.original_lcc_buffer, 0,
           sizeof(state->cleaning.original_lcc_buffer));
}

void telemetry_expire_cleaning_edges(TelemetryState *state, uint64_t at_us) {
    if (state == nullptr || state->cleaning.active) return;
    if (state->cleaning.brew_rise_us != 0 &&
        (at_us < state->cleaning.brew_rise_us ||
         at_us - state->cleaning.brew_rise_us > kCleaningChordWindowUs))
        state->cleaning.brew_rise_us = 0;
    if (state->cleaning.hot_water_rise_us != 0 &&
        (at_us < state->cleaning.hot_water_rise_us ||
         at_us - state->cleaning.hot_water_rise_us > kCleaningChordWindowUs))
        state->cleaning.hot_water_rise_us = 0;
}

void telemetry_cleaning_qualification_advance(TelemetryState *state,
        uint64_t now_us_value, bool input_queue_drained) {
    if (!input_queue_drained) return;
    telemetry_expire_cleaning_edges(state, now_us_value);
}

void telemetry_cleaning_lcc_gap(TelemetryState *state) {
    if (state == nullptr) return;
    state->cleaning.lamps_on_since_us = 0;
    state->cleaning.last_original_lcc_rx_us = 0;
    state->cleaning.pump_level_known = 0;
    state->cleaning.previous_pump_on = 0;
    if (state->cleaning.active)
        state->cleaning.flush_count_uncertain = 1;
    state->cleaning.original_lcc_length = 0;
    memset(state->cleaning.original_lcc_buffer, 0,
           sizeof(state->cleaning.original_lcc_buffer));
}

void telemetry_observe_cleaning_pump(TelemetryState *state,
                                     const uint8_t *frame) {
    if (state == nullptr || frame == nullptr || !state->cleaning.active) return;
    const uint8_t pump_on = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, frame) != 0;
    if (!state->cleaning.pump_level_known) {
        state->cleaning.pump_level_known = 1;
        state->cleaning.previous_pump_on = pump_on;
        return;
    }
    if (state->cleaning.previous_pump_on && !pump_on &&
        state->cleaning.flushes_completed != UINT16_MAX)
        ++state->cleaning.flushes_completed;
    state->cleaning.previous_pump_on = pump_on;
}

void telemetry_note_cleaning_capture(TelemetryState *state,
                                     uint32_t sequence) {
    if (state == nullptr || !state->cleaning.active) return;
    const uint32_t previous = state->cleaning.last_capture_sequence;
    if (sequence == 0 || (previous != 0 && sequence != previous + 1U))
        telemetry_cleaning_lcc_gap(state);
    state->cleaning.last_capture_sequence = sequence;
}

void telemetry_finish_cleaning(TelemetryState *state, uint64_t at) {
    if (state == nullptr || !state->cleaning.active) return;
    state->cleaning.active = 0;
    state->cleaning.preserve_previous_tail = 0;
    state->brew_input.cleaning_shot_id[0] = '\0';
    telemetry_reset_native_shot_timer(state);
    state->brew_active = -1;
    state->gicar_length = 0;
    state->gicar_egress.reset();
    state->gicar_egress_gap_active = true;
    state->lcc_length = 0;
    state->brew_input.timer_state = COFFEE_MACHINE_TIMER_WARMING;
    state->brew_input.timer_known = 0;
    telemetry_reset_cleaning_edges(state);
    state->shot_recorder.qualified_cycle(at,
        state->shot_display_temperature_c, state->shot_display_offset_c, false);
}

void telemetry_observe_cleaning_lamps(TelemetryState *state,
                                      const uint8_t *frame, uint64_t at) {
    if (state == nullptr || frame == nullptr || !state->cleaning.active) return;
    const uint64_t now = now_us();
    if (at == 0 || at > now || now - at > COFFEE_BREW_MAX_INPUT_AGE_US) {
        telemetry_cleaning_lcc_gap(state);
        return;
    }
    const bool both_on = coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED, frame) != 0 &&
        coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_BOTTOM_HOT_WATER_LED, frame) != 0;
    if (!both_on) {
        state->cleaning.lamps_on_since_us = 0;
        return;
    }
    if (state->cleaning.lamps_on_since_us == 0) {
        state->cleaning.lamps_on_since_us = at;
        return;
    }
    if (at > state->cleaning.lamps_on_since_us &&
        at - state->cleaning.lamps_on_since_us > 2000000ULL)
        telemetry_finish_cleaning(state, at);
}

void feed_lcc_cleaning_original(TelemetryState *state, const uint8_t *bytes,
                                size_t length, uint64_t at) {
    if (state == nullptr || !state->cleaning.active) return;
    const coffee_builtin_frame_descriptor_t *descriptor =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    if (bytes == nullptr || length == 0 ||
        length > COFFEE_TRANSPORT_CHUNK_BYTES || at == 0 ||
        descriptor == nullptr) {
        telemetry_cleaning_lcc_gap(state);
        return;
    }
    const uint64_t now = now_us();
    if (at > now || now - at > COFFEE_BREW_MAX_INPUT_AGE_US ||
        (state->cleaning.last_original_lcc_rx_us != 0 &&
         at < state->cleaning.last_original_lcc_rx_us)) {
        telemetry_cleaning_lcc_gap(state);
        return;
    }
    if (state->cleaning.last_original_lcc_rx_us != 0 &&
        at > state->cleaning.last_original_lcc_rx_us &&
        at - state->cleaning.last_original_lcc_rx_us >
            COFFEE_BREW_MAX_INPUT_AGE_US)
        telemetry_cleaning_lcc_gap(state);
    state->cleaning.last_original_lcc_rx_us = at;
    for (size_t i = 0; i < length; ++i) {
        if (state->cleaning.original_lcc_length ==
                sizeof(state->cleaning.original_lcc_buffer))
            telemetry_cleaning_lcc_gap(state);
        const uint8_t byte = bytes[i];
        if (state->cleaning.original_lcc_length == 0 &&
            byte != descriptor->header) {
            telemetry_cleaning_lcc_gap(state);
            continue;
        }
        state->cleaning.original_lcc_buffer[
            state->cleaning.original_lcc_length++] = byte;
        for (;;) {
            while (state->cleaning.original_lcc_length != 0 &&
                   state->cleaning.original_lcc_buffer[0] !=
                       descriptor->header) {
                telemetry_cleaning_lcc_gap(state);
            }
            if (state->cleaning.original_lcc_length < descriptor->length)
                break;
            if (coffee_builtin_frame_validate(
                    COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                    state->cleaning.original_lcc_buffer,
                    descriptor->length)) {
                uint8_t frame[COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH] = {};
                memcpy(frame, state->cleaning.original_lcc_buffer,
                       descriptor->length);
                memmove(state->cleaning.original_lcc_buffer,
                    state->cleaning.original_lcc_buffer + descriptor->length,
                    state->cleaning.original_lcc_length - descriptor->length);
                state->cleaning.original_lcc_length -= descriptor->length;
                telemetry_observe_cleaning_pump(state, frame);
                telemetry_observe_cleaning_lamps(state, frame, at);
                if (!state->cleaning.active) return;
            } else {
                telemetry_cleaning_lcc_gap(state);
                break;
            }
        }
    }
}
void telemetry_enter_cleaning(TelemetryState *state, uint64_t at);
bool telemetry_observe_cleaning_edges(TelemetryState *state, bool brew_rise,
    bool hot_water_rise, bool brew_starts_machine_cycle, uint64_t at);

void reset_steam_mode_after_gap(TelemetryState *state, uint64_t rearm_after_us) {
    state->gicar_length = 0;
    state->lcc_length = 0;
    state->meter.step(COFFEE_METER_GAP, rearm_after_us);
}

bool observe_steam_button(TelemetryState *state, bool pressed, uint64_t at) {
    if (!state->meter.step(COFFEE_METER_BUTTON, at, pressed)) return false;
    state->shot_recorder.native_close_thermal_recovery(
        at, COFFEE_SHOT_THERMAL_CLOSE_STEAM);
    return true;
}

bool observe_lcc_pump_command(TelemetryState *state, bool active, uint64_t at) {
    return state->meter.step(COFFEE_METER_PUMP, at, active,
        coffee_brew_steam_pump_exit_suppressed(&state->brew_input, at));
}
