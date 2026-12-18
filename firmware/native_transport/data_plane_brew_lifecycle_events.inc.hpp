// Decode the bounded queue union and borrow snapshots only under s_lock.
// Applying a transition may emit a recorder event and always runs unlocked.
static void apply_brew_terminal(TelemetryState *state,
                                const TelemetryBrewLifecycleInput &lifecycle) {
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    coffee_profile_trace_entry_t trace = {};
    bool active = false;
    if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP) {
        portENTER_CRITICAL(&s_lock);
        active = s_recipes.status().progress.decision.profile_active;
        trace = s_recipes.trace(COFFEE_PROFILE_TRACE_PREDICTIVE_YIELD);
        coffee_pump_view(coffee_drive_state(&s_pump), nullptr, shot_id);
        portEXIT_CRITICAL(&s_lock);
    }
    const bool consumed = coffee_cycle_event(&state->cycle, &state->brew_input,
        &state->shot_recorder, &lifecycle, nullptr, false, active ? &trace : nullptr,
        shot_id, lifecycle.stop_reason);
    if (consumed) {
        portENTER_CRITICAL(&s_lock);
        coffee_recipes_ack(&s_recipes, &lifecycle, true);
        portEXIT_CRITICAL(&s_lock);
    }
}

static void record_brew_request(TelemetryState *state,
                                const TelemetryBrewLifecycleInput &lifecycle) {
    (void)telemetry_finish_pending_brew_terminal(state);
    coffee_shot_start_t provisional = {};
    portENTER_CRITICAL(&s_lock);
    const bool valid = coffee_recipes_provisional(&s_recipes, &lifecycle, &provisional);
    if (valid) {
        coffee_text_copy(provisional.runtime_id, sizeof(provisional.runtime_id), s_runtime_id);
        coffee_text_copy(provisional.firmware_revision, sizeof(provisional.firmware_revision),
                         s_firmware_revision);
        coffee_text_copy(provisional.profile_revision, sizeof(provisional.profile_revision),
                         s_profile_revision);
    }
    portEXIT_CRITICAL(&s_lock);
    if (valid)
        coffee_cycle_event(&state->cycle, &state->brew_input, &state->shot_recorder,
            &lifecycle, &provisional, false, nullptr, nullptr, nullptr);
}

void process_brew_lifecycle_input(
    TelemetryState *state, const TelemetryBrewLifecycleInput &lifecycle) {
    if (!state || !lifecycle.at_us) return;
    if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
        record_brew_request(state, lifecycle);
        return;
    }
    if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_STOP ||
        lifecycle.kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP ||
        lifecycle.kind == COFFEE_BREW_LIFECYCLE_CANCEL) {
        apply_brew_terminal(state, lifecycle);
        return;
    }
    bool current = false;
    if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_START) {
        portENTER_CRITICAL(&s_lock);
        current = coffee_recipes_start_matches(&s_recipes, &lifecycle);
        portEXIT_CRITICAL(&s_lock);
    }
    coffee_cycle_event(&state->cycle, &state->brew_input, &state->shot_recorder,
        &lifecycle, nullptr, current, lifecycle.kind == COFFEE_BREW_LIFECYCLE_PUMP_ON ?
            &lifecycle.pump_on : nullptr, nullptr, nullptr);
}

bool telemetry_finish_pending_brew_terminal(TelemetryState *state) {
    if (state == nullptr) return false;
    TelemetryBrewLifecycleInput terminal = {};
    portENTER_CRITICAL(&s_lock);
    const auto action = coffee_recipes_deferred(&s_recipes, &terminal,
        terminal.stop_reason, state->cycle->native_shot_timer_owned);
    portEXIT_CRITICAL(&s_lock);
    if (action == COFFEE_BOOK_NONE) return false;
    if (action == COFFEE_BOOK_WAIT_START && s_telemetry_queue != nullptr &&
        uxQueueMessagesWaiting(s_telemetry_queue) != 0U) return false;

    // The single pending terminal is handled by this existing telemetry
    // owner as soon as START has reached the recorder. Do not wait for a busy
    // sensor/capture queue to become empty.
    apply_brew_terminal(state, terminal);
    return true;
}

void telemetry_recover_brew_recording(TelemetryState *state) {
    TelemetryBrewLifecycleInput event = {};
    uint64_t request_us, admission_us, start_us;
    portENTER_CRITICAL(&s_lock);
    if (!coffee_recipes_update(&s_recipes, COFFEE_BOOK_RECOVER)) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    request_us = s_recipes.status().request.requested_us;
    admission_us = s_recipes.status().request.admission_us;
    start_us = s_recipes.status().request.execution_start_us;
    memcpy(event.provisional_shot_id, s_recipes.status().request.shot_id, sizeof(event.provisional_shot_id));
    portEXIT_CRITICAL(&s_lock);
    if (state->cycle->native_shot_timer_owned &&
        strcmp(state->cycle->native_shot_id, event.provisional_shot_id) == 0) return;
    event.kind = COFFEE_BREW_LIFECYCLE_REQUEST;
    event.at_us = request_us;
    process_brew_lifecycle_input(state, event);
    if (admission_us != 0) state->shot_recorder.native_admission(admission_us);
    if (start_us != 0) {
        event.kind = COFFEE_BREW_LIFECYCLE_START;
        event.at_us = start_us;
        process_brew_lifecycle_input(state, event);
    }
}
