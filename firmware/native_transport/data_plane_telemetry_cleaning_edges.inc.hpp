

void telemetry_enter_cleaning(TelemetryState *state, uint64_t at) {
    if (state == nullptr || state->cleaning.active) return;
    state->shot_recorder.native_close_thermal_recovery(at,
        COFFEE_SHOT_THERMAL_CLOSE_CLEANING);
    const uint64_t shot_start_us = state->shot_started_us;
    const bool original_pump_fresh =
        state->brew_input.original_lcc_known &&
        state->brew_input.original_lcc_rx_us != 0 && at != 0 &&
        at >= state->brew_input.original_lcc_rx_us &&
        at - state->brew_input.original_lcc_rx_us <=
            COFFEE_BREW_MAX_INPUT_AGE_US;
    const uint8_t original_pump_on = state->brew_input.original_pump;
    state->cleaning.active = 1;
    state->cleaning.flushes_completed = 0;
    state->cleaning.flush_count_uncertain = 0;
    coffee_shot_live_summary_t live = {};
    state->shot_recorder.live_summary(&live);
    state->cleaning.preserve_previous_tail =
        shot_start_us == 0 && live.phase == COFFEE_SHOT_LIVE_TAIL;
    state->brew_input.cleaning_shot_id[0] = '\0';
    if (shot_start_us != 0) {
        (void)state->shot_recorder.discard_current(at, shot_start_us,
            state->brew_input.cleaning_shot_id,
            sizeof(state->brew_input.cleaning_shot_id));
    }
    telemetry_reset_native_shot_timer(state);
    state->brew_input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    telemetry_reset_cleaning_edges(state);
    state->cleaning.flush_count_uncertain = original_pump_fresh ? 0 : 1;
    if (original_pump_fresh) {
        state->cleaning.pump_level_known = 1;
        state->cleaning.previous_pump_on = original_pump_on ? 1U : 0U;
    }
}

bool telemetry_observe_cleaning_edges(TelemetryState *state, bool brew_rise,
        bool hot_water_rise, bool brew_starts_machine_cycle, uint64_t at) {
    if (state == nullptr || state->cleaning.active) return false;
    telemetry_expire_cleaning_edges(state, at);
    if (brew_rise)
        state->cleaning.brew_rise_us = brew_starts_machine_cycle ? at : 0;
    if (hot_water_rise) state->cleaning.hot_water_rise_us = at;
    const uint64_t brew_edge_us = state->cleaning.brew_rise_us;
    const uint64_t hot_water_edge_us = state->cleaning.hot_water_rise_us;
    const bool edges_within_window = brew_edge_us != 0 &&
        hot_water_edge_us != 0 &&
        (brew_edge_us >= hot_water_edge_us ?
            brew_edge_us - hot_water_edge_us <= kCleaningChordWindowUs :
            hot_water_edge_us - brew_edge_us <= kCleaningChordWindowUs);
    const bool chord_completes_cycle = edges_within_window &&
        (brew_starts_machine_cycle ||
         (hot_water_rise && !brew_rise &&
          state->cleaning.brew_rise_us != 0));
    if (!chord_completes_cycle) return false;
    telemetry_enter_cleaning(state, at);
    state->brew_input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    state->brew_input.timer_known = 1;
    return true;
}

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
    if (state->cleaning.active) {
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
