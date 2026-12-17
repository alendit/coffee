

void telemetry_gicar_egress_gap(TelemetryState *state, uint64_t at) {
    const uint64_t gap_at = at < state->shot_recorder_last_us ?
        state->shot_recorder_last_us : at;
    if (!state->gicar_egress_gap_active) {
        if (state->native_shot_timer_owned) {
            // A missing forwarded frame says nothing about the incoming
            // machine signals. Only the brew owner can end this shot.
            state->shot_recorder.transport_gap(gap_at,
                COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
        } else {
            ++state->brew_input.telemetry_gap_generation;
            state->shot_recorder.stale_machine(gap_at);
            state->shot_recorder.native_close_thermal_recovery(gap_at,
                COFFEE_SHOT_THERMAL_CLOSE_POWER_OR_TELEMETRY);
        }
        state->gicar_egress_gap_active = true;
    }
    state->gicar_egress.reset();
    if (!state->native_shot_timer_owned) {
        telemetry_reset_native_shot_timer(state);
        state->brew_active = -1;
        telemetry_reset_cleaning_edges(state);
    }
    if (gap_at > state->shot_recorder_last_us)
        state->shot_recorder_last_us = gap_at;
}

bool telemetry_observe_gicar_egress(TelemetryState *state,
                                    const uint8_t *frame, uint64_t at) {
    if (at == 0 || at < state->shot_recorder_last_us) {
        telemetry_gicar_egress_gap(state, at);
        return false;
    }
    const bool pressed = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, frame) != 0;
    if (state->cleaning->active) {
        state->brew_active = pressed ? 1 : 0;
        state->gicar_egress_gap_active = false;
        state->shot_recorder_last_us = at;
        return true;
    }

    if (state->native_shot_timer_owned ||
        state->suppress_egress_brew_edges) {
        state->brew_active = pressed ? 1 : 0;
        if (!state->native_shot_timer_owned && !pressed)
            state->suppress_egress_brew_edges = false;
        state->gicar_egress_gap_active = false;
        state->shot_recorder.qualified_cycle(at,
            state->shot_display_temperature_c, state->shot_display_offset_c,
            state->shot_started_us != 0);
        state->shot_recorder_last_us = at;
        return true;
    }

    if (state->brew_active < 0) {
        state->brew_active = pressed ? 1 : 0;
    } else if (state->brew_active == 0 && pressed) {
        if (state->shot_started_us == 0) {
            state->shot_started_us = at;
        } else if (at < state->shot_started_us) {
            telemetry_gicar_egress_gap(state, at);
            return false;
        } else {
            state->last_shot_ms = static_cast<uint32_t>(
                (at - state->shot_started_us) / 1000ULL);
            state->shot_started_us = 0;
        }
        state->brew_active = 1;
    } else {
        state->brew_active = pressed ? 1 : 0;
    }
    state->gicar_egress_gap_active = false;
    state->shot_recorder.qualified_cycle(at,
        state->shot_display_temperature_c, state->shot_display_offset_c,
        state->shot_started_us != 0);
    state->shot_recorder_last_us = at;
    return true;
}
