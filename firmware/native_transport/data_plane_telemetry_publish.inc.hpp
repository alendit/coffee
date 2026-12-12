

// Build/publish only after thermal recording has returned, so the machine
// snapshot frame does not overlap either thermal emitter's callback chain.
__attribute__((noinline))
void publish_machine_snapshot(TelemetryState *state, uint64_t now,
    float configured_target_c, float steam_target_c,
    const TemperatureDisplayProfile &profile) {
    coffee_machine_snapshot_t snapshot = {};
    snapshot.temperature_c = state->temperature_c;
    snapshot.sensor_temperature_c = state->sensor_c;
    snapshot.target_temperature_c = configured_target_c;
    snapshot.steam_target_temperature_c = steam_target_c;
    snapshot.effective_target_temperature_c = profile.effective_target_c;
    snapshot.display_offset_c = profile.display_offset_c;
    snapshot.steam_mode = profile.steam_active;
    snapshot.steam_mode_known = state->steam_mode_known;
    snapshot.steam_mode_on_us = state->steam_mode_on_us;
    snapshot.steam_mode_source = state->steam_mode_source;
    snapshot.cleaning_flush_count = state->cleaning.flushes_completed;
    snapshot.cleaning_flush_count_uncertain =
        state->cleaning.flush_count_uncertain;
    snapshot.sample_age_ms = state->last_frame_us == 0 ? UINT32_MAX :
        static_cast<uint32_t>((now - state->last_frame_us) / 1000ULL);
    snapshot.sample_rx_us = state->last_frame_us;
    snapshot.lcc_bytes = state->lcc_bytes;
    snapshot.gicar_bytes = state->gicar_bytes;
    snapshot.sequence = state->sequence;
    snapshot.heater_percent = state->heater_count == 0 ? -1 :
        static_cast<int16_t>((state->heater_on * 100U) / state->heater_count);
    snapshot.heater_samples = static_cast<uint16_t>(state->heater_count);
    snapshot.graph_count = state->graph_count;
    snapshot.graph_epoch = state->graph_epoch;
    snapshot.graph_sequence = state->graph_sequence;
    snapshot.graph_head_us = state->graph_at_us;
    memcpy(snapshot.graph_tenths, state->graph,
           state->graph_count * sizeof(state->graph[0]));
    memcpy(snapshot.heater_graph_percent, state->heater_graph,
           state->graph_count * sizeof(state->heater_graph[0]));
    memcpy(snapshot.graph_timestamps_us, state->graph_timestamps_us,
           state->graph_count * sizeof(state->graph_timestamps_us[0]));
    telemetry_publish_shot_timer(state, &snapshot, now);
    coffee_brew_input_t brew_input = state->brew_input;
    brew_input.now_us = now;
    brew_input.sensor_temperature_c = state->sensor_c;
    brew_input.steam_mode_known = state->steam_mode_known ? 1U : 0U;
    brew_input.steam_mode = state->steam_mode ? 1U : 0U;
    brew_input.timer_state = snapshot.timer_state;
    brew_input.timer_known = snapshot.sample_age_ms <= kFreshMs &&
        (state->native_shot_timer_owned ||
         state->brew_active >= 0 || state->brew_input_active >= 0 ||
         state->cleaning.active) ? 1U : 0U;
    portENTER_CRITICAL(&s_lock);
    snapshot.shot_history_revision = s_snapshot.shot_history_revision;
    bool display_changed = display_snapshot_changed(s_snapshot, snapshot);
    s_snapshot = snapshot;
    s_brew_observations.publish_telemetry_input_locked(brew_input);
    s_machine_powered_at_us = state->powered_at_us;
    if (s_machine_event_ring != nullptr) {
        brew_input.machine_event_sequence = s_machine_event_ring->sequence;
        brew_input.machine_event_lost = s_machine_event_ring->lost;
    }
    state->brew_input = brew_input;
    const bool reset_pump_target = coffee_pump_strength_update_steam_mode(
        &s_pump_strength, snapshot.steam_mode);
    if (display_changed) {
    }
    portEXIT_CRITICAL(&s_lock);
    if (reset_pump_target) {
        coffee_uart_startup_prime_cancel();
        pump_strength_notify_worker();
    }
}

// Snapshot construction must not overlap thermal recording or finalization.
__attribute__((noinline))
void publish_telemetry_snapshot(TelemetryState *state, uint64_t now) {
    if (state->cleaning.active &&
        state->cleaning.last_original_lcc_rx_us != 0 &&
        now > state->cleaning.last_original_lcc_rx_us &&
        now - state->cleaning.last_original_lcc_rx_us >
            COFFEE_BREW_MAX_INPUT_AGE_US)
        telemetry_cleaning_lcc_gap(state);
    float configured_target_c;
    float steam_target_c;
    portENTER_CRITICAL(&s_lock);
    configured_target_c = s_target_c;
    steam_target_c = s_steam_target_c;
    portEXIT_CRITICAL(&s_lock);
    const TemperatureDisplayProfile profile = temperature_display_profile(
        configured_target_c, steam_target_c,
        state->steam_mode_known, state->steam_mode);
    state->temperature_c = isfinite(state->sensor_c) ?
        state->sensor_c - profile.display_offset_c : NAN;
    heater_prune(state, now);
    sample_shot_thermal_context(state, now, profile.display_offset_c);
    if (state->graph_at_us == 0 || now - state->graph_at_us >= 1000000ULL) {
        bool fresh = state->last_frame_us != 0 &&
                     now - state->last_frame_us <= static_cast<uint64_t>(kFreshMs) * 1000ULL;
        int16_t value = fresh && isfinite(state->temperature_c) ?
                        static_cast<int16_t>(lrintf(state->temperature_c * 10.0f)) :
                        kNoGraphPoint;
        bool heater_fresh = state->heater_count != 0 &&
            now - state->heater_times[(state->heater_head + state->heater_count - 1U) % 1024U]
                <= static_cast<uint64_t>(kFreshMs) * 1000ULL;
        int16_t heater = heater_fresh ?
            static_cast<int16_t>((state->heater_on * 100U) / state->heater_count) :
            kNoGraphPoint;
        graph_add(state, value, heater, now);
    }
    publish_machine_snapshot(state, now, configured_target_c, steam_target_c,
                             profile);
}

// Keep stale-shot finalization on a small frame, before allocating the large
// publication snapshot. Both paths run sequentially on the telemetry owner.
__attribute__((noinline))
void publish_telemetry(TelemetryState *state, uint64_t now) {
    if (begin_stale_gap(state, now)) {
        state->gicar_length = 0;
        state->lcc_length = 0;
        if (state->powered) reset_machine_activity_after_gap(state);
    }
    publish_telemetry_snapshot(state, now);
}
