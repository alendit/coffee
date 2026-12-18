

void heater_prune(TelemetryState *state, uint64_t now) {
    state->meter.step(COFFEE_METER_SETTLE, now);
}

void heater_add(TelemetryState *state, uint64_t at, bool active) {
    state->meter.step(COFFEE_METER_HEATER, at, active);
}

extern "C" void coffee_cycle_thermal(CoffeeCycle *, coffee_brew_input_t *,
    CoffeeShotRecorder *, const coffee_brew_status_t *, const coffee_meter_view_t *,
    const coffee_drive_inlet_t *, const coffee_thermal_reading_t *);

void sample_shot_thermal_context(TelemetryState *state, uint64_t now,
                                 float display_offset_c) {
    if (state == nullptr || now == 0) return;
    coffee_thermal_reading_t input = {};
    input.at_us = now;
    input.display_offset_c = display_offset_c;
    coffee_brew_runtime_status(&state->thermal_brew_status);
    portENTER_CRITICAL(&s_lock);
    coffee_pump_view(coffee_drive_state(&s_pump), nullptr, nullptr, nullptr, &state->thermal_flow);
    input.pending = s_recipes.status().recording_pending;
    input.output_valid = s_brew_observations.recent_output_flow_locked(
        now, &input.output_flow, &input.output_us);
    portEXIT_CRITICAL(&s_lock);
    coffee_cycle_thermal(&state->cycle, &state->brew_input, &state->shot_recorder,
        &state->thermal_brew_status, &state->meter.view(), &state->thermal_flow, &input);
}
