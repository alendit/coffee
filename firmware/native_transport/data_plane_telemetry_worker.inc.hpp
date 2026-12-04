void telemetry_task(void *context) {
    coffee_startup_diagnostics_checkpoint(
        "telemetry_task_enter", "telemetry", "enter", nullptr);
    // The single-owner state is constructed in PSRAM before this worker starts;
    // pass it as task context instead of reserving its 17 KiB in internal RAM.
    TelemetryState &telemetry = *static_cast<TelemetryState *>(context);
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
    for (;;) {
        uint32_t loss_ack = shot_loss_ack_snapshot();
        if (loss_ack != 0 && loss_ack != telemetry.shot_loss_ack_seen) {
            telemetry.shot_recorder.acknowledge_loss(loss_ack);
            telemetry.shot_loss_ack_seen = loss_ack;
        }
        TelemetryInput input = {};
        const uint64_t wait_started_us = now_us();
        TickType_t telemetry_wait_ticks = pdMS_TO_TICKS(100);
        // Wake at cleaning qualification even if no newer phase/input arrives.
        const uint64_t provisional_brew_rise_us =
            telemetry.cleaning.brew_rise_us;
        if (!telemetry.cleaning.active && provisional_brew_rise_us != 0 &&
            provisional_brew_rise_us <=
                UINT64_MAX - kCleaningChordWindowUs - 1ULL) {
            const uint64_t qualification_deadline_us =
                provisional_brew_rise_us + kCleaningChordWindowUs + 1ULL;
            if (qualification_deadline_us <= wait_started_us) {
                telemetry_wait_ticks = 0;
            } else {
                const uint64_t remaining_ms =
                    (qualification_deadline_us - wait_started_us + 999ULL) /
                    1000ULL;
                TickType_t qualification_wait_ticks =
                    pdMS_TO_TICKS((uint32_t)remaining_ms);
                if (qualification_wait_ticks == 0)
                    qualification_wait_ticks = 1;
                if (qualification_wait_ticks < telemetry_wait_ticks)
                    telemetry_wait_ticks = qualification_wait_ticks;
            }
        }
        const bool received = s_telemetry_queue != nullptr &&
            xQueueReceive(s_telemetry_queue, &input,
                          telemetry_wait_ticks) == pdTRUE;
        telemetry_sync_stop_input_run(&telemetry);
        uint32_t dropped = telemetry_dropped_snapshot();
        uint32_t previously_dropped = telemetry.telemetry_dropped_seen;
        uint64_t drop_observed_us = now_us();
        if (telemetry_apply_drop_count(&telemetry, dropped,
                                       drop_observed_us)) {
            machine_event_push_gap(dropped - previously_dropped,
                                   drop_observed_us);
        }
        if (received) {
            process_telemetry_input(&telemetry, input);
        }
        const bool input_queue_drained = s_telemetry_queue == nullptr ||
            uxQueueMessagesWaiting(s_telemetry_queue) == 0;
        telemetry_cleaning_qualification_advance(&telemetry, now_us(),
            input_queue_drained);
        (void)telemetry_finish_pending_brew_terminal(&telemetry);
        telemetry_recover_brew_recording(&telemetry);
        telemetry_apply_scale_drops(&telemetry);
        telemetry_apply_pressure_drops(&telemetry);
        telemetry_advance_scale_watermark_if_drained(&telemetry);
        dropped = telemetry_dropped_snapshot();
        previously_dropped = telemetry.telemetry_dropped_seen;
        drop_observed_us = now_us();
        if (telemetry_apply_drop_count(&telemetry, dropped,
                                       drop_observed_us)) {
            machine_event_push_gap(dropped - previously_dropped,
                                   drop_observed_us);
        }
        publish_telemetry(&telemetry, now_us());
        if (s_telemetry_queue != nullptr) {
            uint32_t depth = uxQueueMessagesWaiting(s_telemetry_queue);
            portENTER_CRITICAL(&s_lock);
            s_status.telemetry_queue_depth = depth;
            portEXIT_CRITICAL(&s_lock);
        }
        publish_shot_live_status(&telemetry);
        pump_strength_startup_gate_notify(&telemetry);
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

TelemetryState *create_telemetry_state() {
    void *storage = heap_caps_malloc(sizeof(TelemetryState),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == nullptr) return nullptr;
    return new (storage) TelemetryState{};
}

void destroy_telemetry_state(TelemetryState *state) {
    if (state == nullptr) return;
    state->~TelemetryState();
    heap_caps_free(state);
}
