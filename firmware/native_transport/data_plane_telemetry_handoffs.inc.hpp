

bool begin_stale_gap(TelemetryState *state, uint64_t at) {
    const bool stale = state->last_frame_us != 0 &&
        at > state->last_frame_us &&
        at - state->last_frame_us > static_cast<uint64_t>(kFreshMs) * 1000ULL;
    if (!stale) {
        state->stale_gap_active = false;
        return false;
    }
    if (state->stale_gap_active) return false;
    state->shot_recorder.stale_machine(at);
    state->shot_recorder.native_close_thermal_recovery(at,
        COFFEE_SHOT_THERMAL_CLOSE_POWER_OR_TELEMETRY);
    reset_steam_mode_after_gap(state, at);
    ++state->brew_input.telemetry_gap_generation;
    state->brew_input.gicar_known = 0;
    state->brew_input.lcc_known = 0;
    state->brew_input.original_lcc_known = 0;
    state->brew_input.original_pump = 0;
    state->brew_input.original_valve = 0;
    state->brew_input.original_lcc_rx_us = 0;
    state->brew_input.brew_button = 0;
    state->brew_input.steam_button = 0;
    state->brew_input.hot_water_button = 0;
    state->brew_input.pump = 0;
    state->brew_input.valve = 0;
    state->stale_gap_active = true;
    return true;
}

void reset_machine_activity_after_gap(TelemetryState *state) {
    state->powered = false;
    state->powered_at_us = 0;
    telemetry_reset_native_shot_timer(state);
    state->brew_active = -1;
    state->brew_input_active = -1;
    state->shot_recorder_last_us = 0;
    state->shot_display_temperature_c = NAN;
    state->shot_display_offset_c = NAN;
    state->gicar_egress.reset();
    state->gicar_egress_gap_active = true;
    telemetry_reset_cleaning_edges(state);
}

bool telemetry_apply_drop_count(TelemetryState *state, uint32_t dropped,
                                uint64_t now) {
    if (dropped == state->telemetry_dropped_seen) return false;
    state->telemetry_dropped_seen = dropped;
    state->shot_recorder.transport_gap(now,
        COFFEE_SHOT_QUALITY_TELEMETRY_GAP |
        COFFEE_SHOT_QUALITY_HEAT_LOSS |
        COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL);
    ++state->brew_input.telemetry_gap_generation;
    state->brew_input.gicar_known = 0;
    state->brew_input.lcc_known = 0;
    state->brew_input.original_lcc_known = 0;
    state->brew_input.original_pump = 0;
    state->brew_input.original_valve = 0;
    state->brew_input.original_lcc_rx_us = 0;
    state->brew_input.brew_button = 0;
    state->brew_input.steam_button = 0;
    state->brew_input.hot_water_button = 0;
    state->brew_input.pump = 0;
    state->brew_input.valve = 0;
    reset_steam_mode_after_gap(state, now);
    state->gicar_length = 0;
    state->gicar_egress.reset();
    state->lcc_length = 0;
    if (!state->native_shot_timer_owned) telemetry_reset_native_shot_timer(state);
    state->brew_active = -1;
    state->brew_input_active = -1;
    state->gicar_egress_gap_active = true;
    if (now > state->shot_recorder_last_us)
        state->shot_recorder_last_us = now;
    telemetry_reset_cleaning_edges(state);
    state->stale_gap_active = state->last_frame_us != 0 &&
        now - state->last_frame_us > static_cast<uint64_t>(kFreshMs) * 1000ULL;
    return true;
}

static void telemetry_sync_scale_readiness(TelemetryState *state,
                                           uint64_t at_us) {
    if (state == nullptr || at_us == 0U) return;
    coffee_ble_output_stop_snapshot_t ble = {};
    if (!coffee_ble_output_stop_snapshot(&ble)) return;

    coffee_shot_scale_event_t event = {};
    event.kind = COFFEE_SHOT_SCALE_QUALITY;
    event.received_us = at_us;
    event.address_type = ble.address_type;
    memcpy(event.address, ble.address, sizeof(event.address));
    event.generation = ble.sample_generation;
    event.scale_sequence = ble.sample_sequence;
    event.count = 1U;
    if (ble.selected) {
        event.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
        event.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
        state->shot_recorder.scale_event(event);
    }
    if (ble.selected && ble.connected && ble.ready) {
        event.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
        event.quality_flags = 0U;
    } else {
        event.reason = COFFEE_SHOT_SCALE_REASON_DISCONNECT;
        event.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DISCONNECT;
    }
    state->shot_recorder.scale_event(event);
    state->shot_recorder.advance_scale_watermark(at_us);
}

void telemetry_stop_input_boundary(TelemetryState *state, bool run_active,
                                   uint32_t run_generation,
                                   uint32_t lifecycle_epoch,
                                   uint64_t admission_us,
                                   uint32_t capture_sequence_cutoff) {
    const uint32_t next_gap = coffee_stop_input_next_epoch(
        state->brew_input.telemetry_gap_generation);
    char cleaning_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    memcpy(cleaning_shot_id, state->brew_input.cleaning_shot_id,
           sizeof(cleaning_shot_id));
    const uint64_t at_us = now_us();
    state->shot_recorder.uart_run_boundary(at_us);
    state->native_shot_id[0] = '\0';
    reset_steam_mode_after_gap(state, at_us);
    reset_machine_activity_after_gap(state);
    state->brew_input = {};
    state->brew_input.telemetry_gap_generation = next_gap;
    state->brew_input.steam_mode_known = 1;
    if (state->cleaning.active)
        memcpy(state->brew_input.cleaning_shot_id, cleaning_shot_id,
               sizeof(state->brew_input.cleaning_shot_id));
    state->brew_input.steam_mode = 0;
    state->gicar_length = 0;
    state->lcc_length = 0;
    state->last_frame_us = 0;
    state->sensor_c = NAN;
    state->heater_head = 0;
    state->heater_count = 0;
    state->heater_on = 0;
    state->steam_mode = false;
    state->steam_mode_known = true;
    state->steam_mode_on_us = 0;
    state->steam_mode_source = COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW;
    state->steam_button_armed = false;
    state->lcc_pump_edge_armed = false;
    state->steam_rearm_after_us = at_us;
    state->stale_gap_active = false;
    telemetry_reset_cleaning_edges(state);
    state->stop_input_run_active = run_active;
    state->stop_input_run_generation = run_generation;
    state->stop_input_lifecycle_epoch = lifecycle_epoch;
    state->stop_input_admission_us = admission_us;
    state->stop_input_capture_sequence_cutoff = capture_sequence_cutoff;
    telemetry_sync_scale_readiness(state, at_us);
}

void telemetry_sync_stop_input_run(TelemetryState *state) {
    if (!s_brew_observations.stop_input_epoch_changed(
            state->stop_input_lifecycle_epoch)) return;
    portENTER_CRITICAL(&s_lock);
    const BrewObservationStopRun run =
        s_brew_observations.stop_input_run_locked();
    portEXIT_CRITICAL(&s_lock);
    if (run.lifecycle_epoch == state->stop_input_lifecycle_epoch) return;
    telemetry_stop_input_boundary(state, run.run_active, run.run_generation,
        run.lifecycle_epoch, run.admission_us, run.capture_sequence_cutoff);
}

void telemetry_mark_stop_input_gap(TelemetryState *state, uint64_t at_us) {
    state->shot_recorder.transport_gap(at_us,
        COFFEE_SHOT_QUALITY_TELEMETRY_GAP |
        COFFEE_SHOT_QUALITY_HEAT_LOSS |
        COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL);
    state->brew_input.telemetry_gap_generation = coffee_stop_input_next_epoch(
        state->brew_input.telemetry_gap_generation);
    state->brew_input.gicar_known = 0;
    state->brew_input.lcc_known = 0;
    state->brew_input.timer_known = 0;
    state->brew_input.brew_button = 0;
    state->brew_input.brew_button_rx_us = 0;
    state->brew_input.brew_rise_rx_us = 0;
    state->brew_input.last_gicar_rx_us = 0;
    state->brew_input.last_lcc_rx_us = 0;
    state->brew_input.original_lcc_known = 0;
    state->brew_input.original_pump = 0;
    state->brew_input.original_valve = 0;
    state->brew_input.original_lcc_rx_us = 0;
    state->gicar_length = 0;
    state->lcc_length = 0;
    reset_steam_mode_after_gap(state, at_us);
    reset_machine_activity_after_gap(state);
    telemetry_reset_cleaning_edges(state);
    state->last_frame_us = 0;
}
