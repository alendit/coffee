

void telemetry_apply_capture_drops(TelemetryState *state) {
    portENTER_CRITICAL(&s_lock);
    const uint32_t dropped = coffee_capture_drops_locked();
    portEXIT_CRITICAL(&s_lock);
    const uint32_t previous = state->cycle->telemetry_dropped_seen;
    const uint64_t observed_us = now_us();
    if (telemetry_apply_drop_count(state, dropped, observed_us))
        machine_event_push_gap(dropped - previous, observed_us);
}

void telemetry_apply_scale_drops(TelemetryState *state) {
    coffee_shot_scale_event_t event = {};
    portENTER_CRITICAL(&s_lock);
    const bool lost = coffee_scale_loss_locked(&event);
    portEXIT_CRITICAL(&s_lock);
    if (lost)
        coffee_cycle_scale(&state->cycle, &state->shot_recorder, &event, true);
}

void telemetry_apply_pressure_drops(TelemetryState *state) {
    coffee_pressure_event_t event = {};
    portENTER_CRITICAL(&s_lock);
    const bool lost = coffee_pressure_loss_locked(&event);
    portEXIT_CRITICAL(&s_lock);
    if (lost)
        coffee_cycle_pressure(&state->cycle, &state->shot_recorder, &event, true);
}

void telemetry_advance_scale_watermark_if_drained(TelemetryState *state) {
    if (state == nullptr || s_telemetry_queue == nullptr ||
        uxQueueMessagesWaiting(s_telemetry_queue) != 0) return;
    // The shared queue carries both machine captures and scale events. Once
    // it is drained, all preceding machine inputs have reached the recorder;
    // monotonic progress lets idle scale events leave the bounded reorder ring.
    coffee_cycle_scale_drained(&state->shot_recorder, now_us());
    coffee_cycle_pressure_drained(&state->shot_recorder, now_us());
}
