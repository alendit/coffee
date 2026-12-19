extern "C" void coffee_data_plane_set_identity(const char *runtime_id,
                                                 const char *profile_revision,
                                                 const char *firmware_revision,
                                                 const char *transport_revision) {
    portENTER_CRITICAL(&s_lock);
    const bool notify_pump_worker = coffee_identity_bind_locked(
        s_pump_strength_initialized ? &s_pump : nullptr, runtime_id,
        profile_revision, firmware_revision, transport_revision);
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
    const bool sent = xQueueSend(queue, &input, 0) == pdTRUE;
    const uint32_t depth = sent ? uxQueueMessagesWaiting(queue) : 0;
    portENTER_CRITICAL(&s_lock);
    coffee_capture_receipt_locked(sent, depth);
    portEXIT_CRITICAL(&s_lock);
}

#include "sensor_ingress.hpp"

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
    coffee_target_read(&snapshot->target_temperature_c, &snapshot->steam_target_temperature_c);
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
    coffee_machine_refresh(snapshot, now_us());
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
