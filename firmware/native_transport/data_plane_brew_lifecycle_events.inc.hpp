extern "C" void coffee_record_random(uint8_t *bytes) { esp_fill_random(bytes, 16); }

// xQueueSend copies the whole queue item before returning. Only the active
// variant of the lifecycle payload crosses the adapter.
extern "C" bool coffee_record_send(const coffee_recipe_event_t *event,
    const char *reason, const coffee_profile_trace_entry_t *trace, uint32_t *depth) {
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    if (!queue) return false;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_BREW_LIFECYCLE;
    input.value.brew_lifecycle = {};
    auto &payload = input.value.brew_lifecycle;
    static_cast<coffee_recipe_event_t &>(payload) = *event;
    if (trace) payload.pump_on = *trace;
    else memcpy(payload.stop_reason, reason, sizeof(payload.stop_reason));
    if (xQueueSend(queue, &input, 0) != pdTRUE) return false;
    *depth = uxQueueMessagesWaiting(queue);
    return true;
}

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
