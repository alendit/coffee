

void pump_strength_startup_gate_notify(TelemetryState *state);

void telemetry_reset_cleaning_edges(TelemetryState *state) {
    coffee_cleaning_reset(&state->cleaning, &state->brew_input,
                          &state->brew_input_active);
}

void telemetry_cleaning_qualification_advance(TelemetryState *state,
        uint64_t now_us_value, bool input_queue_drained) {
    coffee_cleaning_expire(&state->cleaning, now_us_value, input_queue_drained);
}

void reset_steam_mode_after_gap(TelemetryState *state, uint64_t rearm_after_us) {
    state->frames.discard();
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
