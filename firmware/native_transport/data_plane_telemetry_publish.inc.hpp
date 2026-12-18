

// Build/publish only after thermal recording has returned, so the machine
// snapshot frame does not overlap either thermal emitter's callback chain.
__attribute__((noinline))
void publish_machine_snapshot(TelemetryState *state, uint64_t now,
    float configured_target_c, float steam_target_c,
    const TemperatureDisplayProfile &profile, float temperature_c) {
    coffee_machine_snapshot_t snapshot = {};
    snapshot.temperature_c = temperature_c;
    snapshot.target_temperature_c = configured_target_c;
    snapshot.steam_target_temperature_c = steam_target_c;
    snapshot.effective_target_temperature_c = profile.effective_target_c;
    snapshot.display_offset_c = profile.display_offset_c;
    snapshot.steam_mode = profile.steam_active;
    auto &brew_input = state->brew_input;
    coffee_telemetry_publish(&state->cycle, &brew_input, &state->meter.view(), &snapshot, now);
    portENTER_CRITICAL(&s_lock);
    snapshot.shot_history_revision = s_snapshot.shot_history_revision;
    s_snapshot = snapshot;
    s_brew_observations.publish_telemetry_input_locked(brew_input);
    s_machine_powered_at_us = state->cycle->powered_at_us;
    if (s_machine_event_ring != nullptr) {
        brew_input.machine_event_sequence = s_machine_event_ring->sequence;
        brew_input.machine_event_lost = s_machine_event_ring->lost;
    }
    coffee_drive_request_t steam = {};
    steam.active = snapshot.steam_mode;
    const bool reset_pump_target = coffee_drive_command(&s_pump, COFFEE_DRIVE_STEAM, &steam);
    portEXIT_CRITICAL(&s_lock);
    if (reset_pump_target) {
        coffee_uart_startup_prime_cancel();
        pump_strength_notify_worker();
    }
}

// Snapshot construction must not overlap thermal recording or finalization.
__attribute__((noinline))
void publish_telemetry_snapshot(TelemetryState *state, uint64_t now) {
    coffee_cleaning_age(&state->cycle, now);
    float configured_target_c;
    float steam_target_c;
    portENTER_CRITICAL(&s_lock);
    coffee_target_read(&configured_target_c, &steam_target_c);
    portEXIT_CRITICAL(&s_lock);
    const TemperatureDisplayProfile profile = temperature_display_profile(
        configured_target_c, steam_target_c,
        state->meter.view().steam_mode_known, state->meter.view().steam_mode);
    const float temperature_c = isfinite(state->cycle->sensor_c) ?
        state->cycle->sensor_c - profile.display_offset_c : NAN;
    heater_prune(state, now);
    sample_shot_thermal_context(state, now, profile.display_offset_c);
    state->meter.sample(now, state->cycle->last_frame_us, temperature_c, kFreshMs);
    publish_machine_snapshot(state, now, configured_target_c, steam_target_c,
                             profile, temperature_c);
}

// Keep stale-shot finalization on a small frame, before allocating the large
// publication snapshot. Both paths run sequentially on the telemetry owner.
__attribute__((noinline))
void publish_telemetry(TelemetryState *state, uint64_t now) {
    if (begin_stale_gap(state, now)) {
        if (state->cycle->powered) reset_machine_activity_after_gap(state);
    }
    publish_telemetry_snapshot(state, now);
}
