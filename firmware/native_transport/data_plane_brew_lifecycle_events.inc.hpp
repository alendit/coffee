// Synchronous copies under the same lock as the recipe snapshot.
extern "C" void coffee_record_identity(coffee_shot_start_t *start) {
    coffee_text_copy(start->runtime_id, sizeof(start->runtime_id), s_runtime_id);
    coffee_text_copy(start->firmware_revision, sizeof(start->firmware_revision),
                     s_firmware_revision);
    coffee_text_copy(start->profile_revision, sizeof(start->profile_revision),
                     s_profile_revision);
}

extern "C" bool coffee_record_waiting() {
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    return queue && uxQueueMessagesWaiting(queue) != 0;
}

// Decode only the active member of the telemetry queue union.
void process_brew_lifecycle_input(
    TelemetryState *state, const TelemetryBrewLifecycleInput &event) {
    const bool trace = event.kind == COFFEE_BREW_LIFECYCLE_PUMP_ON;
    coffee_cycle_event(&state->cycle, &state->brew_input, &state->shot_recorder,
                       &event, trace ? &event.pump_on : nullptr,
                       trace ? nullptr : event.stop_reason);
}

bool telemetry_finish_pending_brew_terminal(TelemetryState *state) {
    return coffee_cycle_drain(&state->cycle, &state->brew_input, &state->shot_recorder);
}

void telemetry_recover_brew_recording(TelemetryState *state) {
    coffee_cycle_recover(&state->cycle, &state->brew_input, &state->shot_recorder);
}
