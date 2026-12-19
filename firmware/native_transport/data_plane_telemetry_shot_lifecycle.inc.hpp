

static bool telemetry_machine_stop_observed(
        const TelemetryState *state,
        const coffee_shot_live_summary_t *shot_live) {
    return state && shot_live && coffee_cycle_stop(&state->cycle,
        &state->brew_input, shot_live->start_monotonic_us);
}
