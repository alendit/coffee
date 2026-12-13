template<class Event>
bool submit_sensor_event(SensorIngress &sensor, const TelemetryInput &input,
                         const Event &event, bool quality) {
    sensor.reserve(kCaptureQueueDepth);
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    if (queue && xQueueSend(queue, &input, 0) == pdTRUE) {
        const uint32_t depth = uxQueueMessagesWaiting(queue);
        portENTER_CRITICAL(&s_lock);
        if (depth > s_telemetry_high_water) s_telemetry_high_water = depth;
        portEXIT_CRITICAL(&s_lock);
        return true;
    }
    sensor.release();
    portENTER_CRITICAL(&s_lock);
    sensor.drop_locked(quality && event.count ? event.count : 1,
                       event.loss_first_us ? event.loss_first_us : event.received_us,
                       event.loss_last_us);
    portEXIT_CRITICAL(&s_lock);
    return false;
}

extern "C" void coffee_data_plane_set_identity(const char *runtime_id,
                                                 const char *profile_revision,
                                                 const char *firmware_revision,
                                                 const char *transport_revision) {
    bool notify_pump_worker = false;
    portENTER_CRITICAL(&s_lock);
    const char *next_runtime_id = runtime_id == nullptr ? "" : runtime_id;
    if (strcmp(s_runtime_id, next_runtime_id) != 0) {
        s_display_ui_wake_pending = false;
        s_display_ui_wake_deadline_us = 0;
        if (++s_temperature_learning_reset_epoch == 0)
            s_temperature_learning_reset_epoch = 1;
        if (s_pump_strength_initialized) {
            coffee_pump_flow_settings_t reset_settings = {};
            coffee_pump_flow_settings_default(&reset_settings);
            reset_settings.enabled = 0U;
            if (!coffee_pump_flow_settings_equal(
                    &s_pump_strength.flow_settings, &reset_settings)) {
                const uint32_t previous_generation =
                    s_pump_strength.desired_generation;
                (void)coffee_pump_strength_flow_configure_settings(
                    &s_pump_strength, &reset_settings,
                    s_pump_strength.flow_revision);
                notify_pump_worker = s_pump_strength.desired_generation !=
                    previous_generation;
            }
            memset(&s_pump_flow_model, 0, sizeof(s_pump_flow_model));
            s_pump_flow_model_revision = 0U;
            s_pump_flow_learning_completed_shot_id[0] = '\0';
            s_pump_flow_learning_completed_revision = UINT32_MAX;
            coffee_pump_flow_learning_state_default(&reset_settings,
                &s_pump_flow_learning_state);
        }
    }
    coffee_text_copy(s_runtime_id, sizeof(s_runtime_id), next_runtime_id);
    coffee_text_copy(s_profile_revision, sizeof(s_profile_revision),
        profile_revision == nullptr ? "" : profile_revision);
    coffee_text_copy(s_firmware_revision, sizeof(s_firmware_revision),
        firmware_revision == nullptr ? "" : firmware_revision);
    coffee_text_copy(s_transport_revision, sizeof(s_transport_revision),
        transport_revision == nullptr ? "" : transport_revision);
    portEXIT_CRITICAL(&s_lock);
    if (notify_pump_worker) pump_strength_notify_worker();
}

extern "C" void coffee_data_plane_capture(const coffee_capture_record_t *record) {
    if (record == nullptr) return;
    if (record->length != 0) {
        display_observe_uart_activity();
    }
    // Forwarding starts before telemetry subscribes. There is no stream to
    // mark as interrupted until the queue is published for the first time.
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    if (!queue) return;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_CAPTURE;
    input.value.capture = *record;
    if (xQueueSend(queue, &input, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        if (s_telemetry_dropped != UINT32_MAX) ++s_telemetry_dropped;
        portEXIT_CRITICAL(&s_lock);
    } else {
        const uint32_t depth = uxQueueMessagesWaiting(queue);
        portENTER_CRITICAL(&s_lock);
        if (depth > s_telemetry_high_water) s_telemetry_high_water = depth;
        portEXIT_CRITICAL(&s_lock);
    }
}

extern "C" bool coffee_data_plane_scale_event(
    const coffee_shot_scale_event_t *event) {
    if (event == nullptr || event->received_us == 0 ||
        (event->kind != COFFEE_SHOT_SCALE_SAMPLE &&
         event->kind != COFFEE_SHOT_SCALE_QUALITY)) return false;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_SCALE;
    input.value.scale = *event;
    const bool queued = submit_sensor_event(s_scale_input, input, *event,
                                            event->kind == COFFEE_SHOT_SCALE_QUALITY);
    coffee_data_plane_control_owner_wake_for_scale();
    return queued;
}

extern "C" bool coffee_data_plane_pressure_event(
    const coffee_pressure_event_t *event) {
    if (event == nullptr || event->received_us == 0 ||
        (event->kind != COFFEE_PRESSURE_EVENT_SAMPLE &&
         event->kind != COFFEE_PRESSURE_EVENT_QUALITY) ||
        (event->kind == COFFEE_PRESSURE_EVENT_SAMPLE && !event->has_sample) ||
        (event->kind == COFFEE_PRESSURE_EVENT_QUALITY &&
         event->reason == COFFEE_PRESSURE_REASON_NONE)) return false;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_PRESSURE;
    input.value.pressure = *event;
    return submit_sensor_event(s_pressure_input, input, *event,
                               event->kind == COFFEE_PRESSURE_EVENT_QUALITY);
}

extern "C" bool coffee_data_plane_pressure_status(
    coffee_pressure_status_t *status) {
    if (status == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *status = s_pressure_status;
    portEXIT_CRITICAL(&s_lock);
    coffee_pressure_status_refresh(status, now_us());
    return true;
}

extern "C" bool coffee_data_plane_snapshot(coffee_machine_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *snapshot = s_snapshot;
    snapshot->target_temperature_c = s_target_c;
    snapshot->steam_target_temperature_c = s_steam_target_c;
    snapshot->display_rotation = s_display_geometry.rotation;
    snapshot->display_rotation_requested =
        s_display_rotation_state.requested_rotation;
    snapshot->display_width = s_display_geometry.width;
    snapshot->display_height = s_display_geometry.height;
    snapshot->display_geometry_generation = s_display_geometry.generation;
    snapshot->display_rotation_pending =
        s_display_rotation_state.pending ? 1U : 0U;
    snapshot->display_rotation_error = s_display_rotation_state.error;
    portEXIT_CRITICAL(&s_lock);
    const uint64_t current_us = now_us();
    snapshot->monotonic_us = current_us;
    const TemperatureDisplayProfile profile = temperature_display_profile(
        snapshot->target_temperature_c,
        snapshot->steam_target_temperature_c, snapshot->steam_mode_known,
        snapshot->steam_mode);
    snapshot->effective_target_temperature_c = profile.effective_target_c;
    snapshot->display_offset_c = profile.display_offset_c;
    snapshot->steam_mode = profile.steam_active;
    const uint64_t sample_age_ms = snapshot->sample_rx_us == 0 ? UINT32_MAX :
        (current_us >= snapshot->sample_rx_us ?
            (current_us - snapshot->sample_rx_us) / 1000ULL : 0ULL);
    snapshot->sample_age_ms = sample_age_ms > UINT32_MAX ? UINT32_MAX :
        static_cast<uint32_t>(sample_age_ms);
    if (snapshot->sample_age_ms > kFreshMs) {
        snapshot->temperature_c = NAN;
        snapshot->sensor_temperature_c = NAN;
        snapshot->steam_mode = false;
        snapshot->steam_mode_known = true;
        snapshot->steam_mode_on_us = 0;
        snapshot->steam_mode_source = COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW;
        snapshot->effective_target_temperature_c = snapshot->target_temperature_c;
        snapshot->display_offset_c = 10.0f;
    }
    if (snapshot->timer_state == COFFEE_MACHINE_TIMER_WARMING ||
        snapshot->timer_state == COFFEE_MACHINE_TIMER_COOLING ||
        snapshot->timer_state == COFFEE_MACHINE_TIMER_READY) {
        snapshot->timer_state = coffee_machine_temperature_state(
            snapshot->temperature_c, snapshot->effective_target_temperature_c);
    }
    return true;
}

extern "C" void coffee_data_plane_stop_input_run_begin(
    uint32_t run_generation, uint64_t admission_us,
    uint32_t capture_sequence_cutoff) {
    if (run_generation == 0 || admission_us == 0) return;
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.begin_stop_input_run_locked(run_generation,
        admission_us, capture_sequence_cutoff);
    portEXIT_CRITICAL(&s_lock);
    coffee_data_plane_control_owner_wake();
}

extern "C" void coffee_data_plane_stop_input_run_invalidate(
    uint32_t run_generation) {
    portENTER_CRITICAL(&s_lock);
    const bool changed =
        s_brew_observations.invalidate_stop_input_run_locked(run_generation);
    portEXIT_CRITICAL(&s_lock);
    if (changed) coffee_data_plane_control_owner_wake();
}

extern "C" bool coffee_data_plane_stop_input_snapshot(
    uint32_t run_generation, coffee_stop_input_snapshot_t *snapshot) {
    if (snapshot == nullptr || run_generation == 0) return false;
    portENTER_CRITICAL(&s_lock);
    const bool copied = s_brew_observations.copy_stop_input_locked(
        run_generation, snapshot);
    portEXIT_CRITICAL(&s_lock);
    if (!copied) return false;
    snapshot->read_us = now_us();
    return snapshot->read_us != 0;
}

extern "C" bool coffee_data_plane_stop_learning_completion(
    uint32_t expected_sequence, coffee_shot_completed_summary_t *summary) {
    if (summary == nullptr || expected_sequence == 0) return false;
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.copy_completed_summary_locked(s_status, summary);
    portEXIT_CRITICAL(&s_lock);
    return summary->available != 0 &&
        summary->sequence == expected_sequence;
}

extern "C" bool coffee_data_plane_machine_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_machine_event_batch_t *batch) {
    if (batch == nullptr || limit > COFFEE_MACHINE_EVENT_BATCH_MAX ||
        s_machine_event_ring == nullptr) {
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    bool result = coffee_machine_event_ring_read(
        s_machine_event_ring, after_sequence, limit, batch);
    portEXIT_CRITICAL(&s_lock);
    return result;
}

extern "C" bool coffee_data_plane_brew_input(coffee_brew_input_t *input) {
    if (input == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.copy_brew_input_locked(input);
    portEXIT_CRITICAL(&s_lock);
    return true;
}
