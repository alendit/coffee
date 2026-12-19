

void pump_strength_startup_gate_notify(TelemetryState *state);

void telemetry_cleaning_qualification_advance(TelemetryState *state,
        uint64_t now_us_value, bool input_queue_drained) {
    coffee_cleaning_expire(&state->cycle, now_us_value, input_queue_drained);
}

void reset_steam_mode_after_gap(TelemetryState *state, uint64_t rearm_after_us) {
    state->frames.discard();
    state->meter.step(COFFEE_METER_GAP, rearm_after_us);
}

bool observe_steam_button(TelemetryState *state, bool pressed, uint64_t at) {
    if (!state->meter.step(COFFEE_METER_BUTTON, at, pressed)) return false;
    coffee_cycle_steam(&state->shot_recorder, at);
    return true;
}

bool observe_lcc_pump_command(TelemetryState *state, bool active, uint64_t at) {
    return state->meter.step(COFFEE_METER_PUMP, at, active,
        coffee_brew_steam_pump_exit_suppressed(&state->brew_input, at));
}
