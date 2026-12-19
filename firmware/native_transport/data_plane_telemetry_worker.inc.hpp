extern "C" void telemetry_service(TelemetryTurn &turn) {
    auto &telemetry = *static_cast<TelemetryState *>(turn.context);
    switch (turn.phase) {
    case TelemetryPhase::Initialize:
        coffee_startup_diagnostics_worker(
            "telemetry_task_enter", "telemetry", "enter", nullptr);
        xSemaphoreGive(s_telemetry_startup);
        telemetry_sync_scale_readiness(&telemetry, now_us());
        coffee_startup_diagnostics_worker(
            "telemetry_worker_ready", "telemetry", "ok", nullptr);
        xSemaphoreGive(s_telemetry_startup);
        break;
    case TelemetryPhase::Snapshot:
        turn.rise = telemetry.cycle->cleaning.active ? 0 : telemetry.cycle->cleaning.brew_rise_us;
        turn.now = now_us();
        break;
    case TelemetryPhase::Receive: {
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
    portENTER_CRITICAL(&s_lock);
    const bool became_safe = coffee_drive_observe_idle(
        &s_pump, &state->brew_input, s_status.shot_live.phase, at_us);
    portEXIT_CRITICAL(&s_lock);
    if (became_safe) pump_strength_notify_worker();
}
