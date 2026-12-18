

bool begin_stale_gap(TelemetryState *state, uint64_t at) {
    if (!coffee_cycle_timeout(&state->cycle, &state->brew_input,
                              &state->shot_recorder, at)) return false;
    reset_steam_mode_after_gap(state, at);
    return true;
}

void reset_machine_activity_after_gap(TelemetryState *state) {
    coffee_cycle_stale(&state->cycle, &state->brew_input);
}

bool telemetry_apply_drop_count(TelemetryState *state, uint32_t dropped,
                                uint64_t now) {
    if (!coffee_cycle_drop(&state->cycle, &state->brew_input,
                           &state->shot_recorder, dropped, now)) return false;
    reset_steam_mode_after_gap(state, now);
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
    const uint64_t at_us = now_us();
    coffee_cycle_boundary(&state->cycle, &state->brew_input, &state->shot_recorder, at_us);
    reset_steam_mode_after_gap(state, at_us);
    state->meter.step(COFFEE_METER_CLEAR, at_us);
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
    coffee_cycle_loss(&state->cycle, &state->brew_input, &state->shot_recorder, at_us);
    reset_steam_mode_after_gap(state, at_us);
}
