

static void telemetry_reset_native_shot_timer(TelemetryState *state) {
    if (state == nullptr) return;
    state->shot_started_us = 0;
    state->last_shot_ms = 0;
    state->native_shot_start_us = 0;
    state->native_shot_stop_us = 0;
    state->native_shot_timer_owned = false;
    state->suppress_egress_brew_edges = false;
}

static bool telemetry_machine_stop_observed(
        const TelemetryState *state,
        const coffee_shot_live_summary_t *shot_live) {
    if (state == nullptr || shot_live == nullptr) return false;
    const coffee_brew_input_t &input = state->brew_input;
    const bool original_machine_stop = input.original_lcc_known &&
        input.original_lcc_rx_us >= shot_live->start_monotonic_us &&
        !input.original_pump && !input.original_valve;
    const bool native_owner_stop =
        state->native_shot_start_us == shot_live->start_monotonic_us &&
        state->native_shot_stop_us >= shot_live->start_monotonic_us &&
        state->native_shot_stop_us != 0;
    const bool native_owner_shot =
        state->native_shot_start_us != 0 &&
        state->native_shot_start_us == shot_live->start_monotonic_us;
    if (native_owner_shot) return native_owner_stop;
    return original_machine_stop;
}
