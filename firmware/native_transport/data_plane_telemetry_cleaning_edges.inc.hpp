void telemetry_gicar_egress_gap(TelemetryState *state, uint64_t at) {
    coffee_cycle_gap(&state->cycle, &state->brew_input, &state->shot_recorder, at);
}
