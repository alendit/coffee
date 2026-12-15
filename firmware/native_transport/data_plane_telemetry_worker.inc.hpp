void telemetry_task(void *context) {
    auto &turn = *static_cast<TelemetryTurn *>(context);
    auto &telemetry = *static_cast<TelemetryState *>(turn.context);
    switch (turn.phase) {
    case TelemetryPhase::Initialize:
        coffee_startup_diagnostics_checkpoint(
            "telemetry_task_enter", "telemetry", "enter", nullptr);
        telemetry.temperature_c = NAN;
        telemetry.sensor_c = NAN;
        telemetry.machine_event_callback = machine_event_push_frame;
        telemetry.shot_recorder.configure(recorder_emit_event, nullptr,
                                         recorder_make_start, nullptr);
        telemetry_sync_scale_readiness(&telemetry, now_us());
        for (size_t i = 0; i < COFFEE_GRAPH_POINTS; ++i) {
            telemetry.graph[i] = kNoGraphPoint;
        }
        coffee_startup_diagnostics_checkpoint(
            "telemetry_worker_ready", "telemetry", "ok", nullptr);
        break;
    case TelemetryPhase::Snapshot:
        turn.ack = shot_loss_ack_snapshot();
        turn.rise = telemetry.cleaning.active ? 0 : telemetry.cleaning.brew_rise_us;
        turn.now = now_us();
        break;
    case TelemetryPhase::Receive: {
        if (turn.ack) telemetry.shot_recorder.acknowledge_loss(turn.ack);
        TelemetryInput input = {};
        TickType_t wait = pdMS_TO_TICKS(turn.wait_ms);
        if (turn.wait_ms && wait == 0) wait = 1;
        const bool received = s_telemetry_queue != nullptr &&
            xQueueReceive(s_telemetry_queue, &input, wait) == pdTRUE;
        telemetry_sync_stop_input_run(&telemetry);
        telemetry_apply_capture_drops(&telemetry);
        if (received) process_telemetry_input(&telemetry, input);
        turn.drained = s_telemetry_queue == nullptr ||
            uxQueueMessagesWaiting(s_telemetry_queue) == 0;
        break;
    }
    case TelemetryPhase::Qualify:
        telemetry_cleaning_qualification_advance(&telemetry, now_us(), turn.drained);
        break;
    case TelemetryPhase::Reconcile:
        (void)telemetry_finish_pending_brew_terminal(&telemetry);
        telemetry_recover_brew_recording(&telemetry);
        telemetry_apply_scale_drops(&telemetry);
        telemetry_apply_pressure_drops(&telemetry);
        telemetry_advance_scale_watermark_if_drained(&telemetry);
        telemetry_apply_capture_drops(&telemetry);
        break;
    case TelemetryPhase::Publish:
        publish_telemetry(&telemetry, now_us());
        publish_shot_live_status(&telemetry);
        pump_strength_startup_gate_notify(&telemetry);
        break;
    }
}

void pump_strength_startup_gate_notify(TelemetryState *state) {
    if (state == nullptr) return;
    const uint64_t at_us = now_us();
    bool became_safe = false;
    portENTER_CRITICAL(&s_lock);
    const bool is_safe = coffee_brew_startup_prime_safe(
        &state->brew_input, at_us,
        state->brew_input.timer_state == COFFEE_MACHINE_TIMER_SHOT ||
            state->brew_input.timer_state == COFFEE_MACHINE_TIMER_CLEANING ||
            s_pump_strength.shot_active ||
            !s_brew_observations.shot_idle_locked(s_status),
        s_pump_strength.idle_request_valid != 0 ||
            s_pump_strength.idle_apply_pending != 0,
        s_pump_strength.active_override != 0,
        s_pump_strength.reset_once != 0);
    became_safe = is_safe && !s_pump_startup_telemetry_safe;
    s_pump_startup_telemetry_safe = is_safe;
    portEXIT_CRITICAL(&s_lock);
    if (became_safe) pump_strength_notify_worker();
}
