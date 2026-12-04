

uint32_t telemetry_dropped_snapshot() {
    portENTER_CRITICAL(&s_lock);
    const uint32_t dropped = s_telemetry_dropped;
    portEXIT_CRITICAL(&s_lock);
    return dropped;
}

void telemetry_apply_scale_drops(TelemetryState *state) {
    uint32_t dropped;
    uint64_t first_us;
    uint64_t last_us;
    portENTER_CRITICAL(&s_lock);
    dropped = s_scale_input_dropped;
    first_us = s_scale_input_drop_first_us;
    last_us = s_scale_input_drop_last_us;
    s_scale_input_drop_first_us = 0;
    s_scale_input_drop_last_us = 0;
    portEXIT_CRITICAL(&s_lock);
    if (dropped == state->scale_input_dropped_seen) return;
    const uint32_t delta = dropped - state->scale_input_dropped_seen;
    state->scale_input_dropped_seen = dropped;
    if (state->cleaning.active) {
        coffee_shot_live_summary_t live = {};
        state->shot_recorder.live_summary(&live);
        if (live.phase != COFFEE_SHOT_LIVE_TAIL) return;
    }
    coffee_shot_scale_event_t event = {};
    event.kind = COFFEE_SHOT_SCALE_QUALITY;
    event.reason = COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS;
    event.quality_flags = COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS;
    event.count = delta;
    event.received_us = first_us != 0 ? first_us : now_us();
    event.loss_first_us = event.received_us;
    event.loss_last_us = last_us >= event.received_us ? last_us :
        event.received_us;
    state->shot_recorder.scale_event(event);
}

void telemetry_apply_pressure_drops(TelemetryState *state) {
    if (state == nullptr) return;
    uint32_t dropped;
    uint64_t first_us;
    uint64_t last_us;
    portENTER_CRITICAL(&s_lock);
    dropped = s_pressure_input_dropped;
    first_us = s_pressure_input_drop_first_us;
    last_us = s_pressure_input_drop_last_us;
    s_pressure_input_drop_first_us = 0;
    s_pressure_input_drop_last_us = 0;
    portEXIT_CRITICAL(&s_lock);
    if (dropped == state->pressure_input_dropped_seen) return;
    const uint32_t delta = dropped - state->pressure_input_dropped_seen;
    state->pressure_input_dropped_seen = dropped;
    if (state->cleaning.active) {
        coffee_shot_live_summary_t live = {};
        state->shot_recorder.live_summary(&live);
        if (live.phase != COFFEE_SHOT_LIVE_TAIL) return;
    }
    coffee_pressure_event_t event = {};
    event.kind = COFFEE_PRESSURE_EVENT_QUALITY;
    event.reason = COFFEE_PRESSURE_REASON_INGRESS_LOSS;
    event.quality_flags = COFFEE_PRESSURE_QUALITY_INGRESS_LOSS;
    event.count = delta;
    event.received_us = first_us != 0 ? first_us : now_us();
    event.loss_first_us = event.received_us;
    event.loss_last_us = last_us >= event.received_us ? last_us :
        event.received_us;
    state->shot_recorder.pressure_event(event);
}

void telemetry_advance_scale_watermark_if_drained(TelemetryState *state) {
    if (state == nullptr || s_telemetry_queue == nullptr ||
        uxQueueMessagesWaiting(s_telemetry_queue) != 0) return;
    // The shared queue carries both machine captures and scale events. Once
    // it is drained, all preceding machine inputs have reached the recorder;
    // monotonic progress lets idle scale events leave the bounded reorder ring.
    state->shot_recorder.advance_scale_watermark(now_us());
    state->shot_recorder.advance_pressure_watermark(now_us());
}