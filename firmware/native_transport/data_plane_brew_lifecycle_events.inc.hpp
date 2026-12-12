

void process_brew_lifecycle_input(
    TelemetryState *state, const TelemetryBrewLifecycleInput &lifecycle) {
    if (state == nullptr || lifecycle.at_us == 0) return;
    const bool matched = lifecycle.provisional_shot_id[0] != '\0' &&
        strcmp(state->native_shot_id, lifecycle.provisional_shot_id) == 0;
    if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
        (void)telemetry_finish_pending_brew_terminal(state);
        coffee_shot_start_t provisional = {};
        portENTER_CRITICAL(&s_lock);
        if (s_native_request_recipe_valid && s_native_request_us == lifecycle.at_us &&
            s_native_request_shot_id[0] != '\0' &&
            strcmp(s_native_request_shot_id, lifecycle.provisional_shot_id) == 0) {
            coffee_text_copy(provisional.id, sizeof(provisional.id),
                s_native_request_shot_id);
            coffee_text_copy(provisional.recipe_id,
                sizeof(provisional.recipe_id),
                s_native_request_recipe.id);
            provisional.recipe_revision = s_native_request_recipe.revision;
            provisional.preinfusion_enabled =
                s_native_request_recipe.preinfusion_enabled;
            coffee_text_copy(provisional.runtime_id,
                sizeof(provisional.runtime_id), s_runtime_id);
            coffee_text_copy(provisional.firmware_revision,
                sizeof(provisional.firmware_revision), s_firmware_revision);
            coffee_text_copy(provisional.profile_revision,
                sizeof(provisional.profile_revision), s_profile_revision);
        } else {
            portEXIT_CRITICAL(&s_lock);
            return;
        }
        portEXIT_CRITICAL(&s_lock);
        provisional.requested_monotonic_us = lifecycle.at_us;
        provisional.start_monotonic_us = lifecycle.at_us;
        provisional.metric_definition_revision = 1;
        memcpy(state->native_shot_id, provisional.id, sizeof(state->native_shot_id));
        state->shot_recorder.native_request(lifecycle.at_us,
            lifecycle.provisional_shot_id, &provisional);
    } else if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_ADMISSION) {
        if (matched) state->shot_recorder.native_admission(lifecycle.at_us);
    } else if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_START) {
        portENTER_CRITICAL(&s_lock);
        const bool current = s_native_request_snapshot.execution_start_us == lifecycle.at_us &&
            strcmp(s_native_request_snapshot.shot_id, lifecycle.provisional_shot_id) == 0;
        portEXIT_CRITICAL(&s_lock);
        if (!matched || !current || state->native_shot_start_us == lifecycle.at_us) return;
        state->shot_started_us = lifecycle.at_us;
        state->last_shot_ms = 0;
        state->native_shot_start_us = lifecycle.at_us;
        state->native_shot_stop_us = 0;
        state->native_shot_timer_owned = true;
        state->suppress_egress_brew_edges = true;
        state->brew_active = 1;
        state->brew_input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
        state->brew_input.timer_known = 1;
        state->shot_recorder.native_start(lifecycle.at_us);
    } else if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_NORMAL_START) {
        if (matched) state->shot_recorder.native_normal_brew_start(lifecycle.at_us);
    } else if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_PUMP_ON) {
        state->shot_recorder.profile_transition(lifecycle.provisional_shot_id,
            lifecycle.at_us, lifecycle.pump_on);
    } else if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_STOP ||
               lifecycle.kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP) {
        const bool native_timer_owned = state->native_shot_timer_owned;
        const uint64_t native_start_us = state->native_shot_start_us;
        const uint8_t status =
            lifecycle.terminal_status == COFFEE_SHOT_COMPLETE ||
            lifecycle.terminal_status == COFFEE_SHOT_INTERRUPTED ?
                lifecycle.terminal_status : COFFEE_SHOT_INTERRUPTED;
        if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP) {
            coffee_brew_pump_decision_status_t decision = {};
            char shot_id[COFFEE_SHOT_ID_BYTES] = {};
            portENTER_CRITICAL(&s_lock);
            decision = s_profile_decision;
            memcpy(shot_id, s_pump_strength.shot_id, sizeof(shot_id));
            portEXIT_CRITICAL(&s_lock);
            if (decision.profile_active) {
                coffee_profile_trace_entry_t trace = {};
                trace.stage = decision.profile_stage;
                trace.pump = decision.profile_pump;
                trace.target = decision.profile_target;
                trace.water_ml = decision.profile_water_ml;
                trace.reason = COFFEE_PROFILE_TRACE_PREDICTIVE_YIELD;
                trace.action = COFFEE_PROFILE_FINISH;
                state->shot_recorder.profile_transition(shot_id, lifecycle.at_us, trace);
            }
        }
        if (matched && (!native_timer_owned || lifecycle.at_us >= native_start_us)) {
            state->shot_recorder.native_stop(lifecycle.at_us, status,
                lifecycle.thermal_close_reason, lifecycle.stop_reason);
            state->native_shot_id[0] = '\0';
        }
        if (matched && native_timer_owned && lifecycle.at_us >= native_start_us) {
            state->last_shot_ms = static_cast<uint32_t>(
                (lifecycle.at_us - native_start_us) / 1000ULL);
            state->shot_started_us = 0;
            state->native_shot_stop_us = lifecycle.at_us;
            state->native_shot_timer_owned = false;
            state->brew_active = 0;
            state->brew_input.timer_state = COFFEE_MACHINE_TIMER_LAST_SHOT;
            state->brew_input.timer_known = 1;
        }
        portENTER_CRITICAL(&s_lock);
        if (s_native_request_snapshot.requested_us <= lifecycle.at_us &&
            strcmp(s_native_request_snapshot.shot_id, lifecycle.provisional_shot_id) == 0) {
            s_native_request_snapshot.valid = 0;
            s_native_request_recipe_valid = false;
        }
        if (s_pending_brew_terminal_state == kPendingBrewTerminalQueued &&
            s_pending_brew_terminal.kind == lifecycle.kind &&
            s_pending_brew_terminal.at_us == lifecycle.at_us &&
            s_pending_brew_terminal.terminal_status ==
                lifecycle.terminal_status &&
            s_pending_brew_terminal.thermal_close_reason ==
                lifecycle.thermal_close_reason) {
            memset(&s_pending_brew_terminal, 0,
                   sizeof(s_pending_brew_terminal));
            s_pending_brew_terminal_state = kPendingBrewTerminalEmpty;
        }
        portEXIT_CRITICAL(&s_lock);
    } else if (lifecycle.kind == COFFEE_BREW_LIFECYCLE_CANCEL) {
        if (matched && !state->native_shot_timer_owned) {
            state->shot_recorder.native_cancel(lifecycle.at_us);
            state->native_shot_id[0] = '\0';
        }
        portENTER_CRITICAL(&s_lock);
        if (s_native_request_snapshot.requested_us <= lifecycle.at_us &&
            strcmp(s_native_request_snapshot.shot_id, lifecycle.provisional_shot_id) == 0) {
            s_native_request_recipe_valid = false;
            s_native_request_us = 0;
            s_native_admission_us = 0;
            memset(&s_native_request_snapshot, 0,
                   sizeof(s_native_request_snapshot));
            memset(s_native_request_shot_id, 0,
                   sizeof(s_native_request_shot_id));
        }
        portEXIT_CRITICAL(&s_lock);
    }
}

bool telemetry_finish_pending_brew_terminal(TelemetryState *state) {
    if (state == nullptr) return false;
    TelemetryBrewLifecycleInput terminal = {};
    portENTER_CRITICAL(&s_lock);
    if (s_pending_brew_terminal_state != kPendingBrewTerminalDeferred) {
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    terminal = s_pending_brew_terminal;
    const bool start_pending = !state->native_shot_timer_owned && s_native_request_recipe_valid &&
        s_native_request_us <= terminal.at_us;
    portEXIT_CRITICAL(&s_lock);
    if (start_pending && s_telemetry_queue != nullptr &&
        uxQueueMessagesWaiting(s_telemetry_queue) != 0U) return false;

    // The single pending terminal is handled by this existing telemetry
    // owner as soon as START has reached the recorder. Do not wait for a busy
    // sensor/capture queue to become empty.
    process_brew_lifecycle_input(state, terminal);

    portENTER_CRITICAL(&s_lock);
    if (s_pending_brew_terminal_state == kPendingBrewTerminalDeferred &&
        s_pending_brew_terminal.kind == terminal.kind &&
        s_pending_brew_terminal.at_us == terminal.at_us &&
        s_pending_brew_terminal.terminal_status == terminal.terminal_status &&
        s_pending_brew_terminal.thermal_close_reason ==
            terminal.thermal_close_reason) {
        memset(&s_pending_brew_terminal, 0, sizeof(s_pending_brew_terminal));
        s_pending_brew_terminal_state = kPendingBrewTerminalEmpty;
    }
    portEXIT_CRITICAL(&s_lock);
    return true;
}

void telemetry_recover_brew_recording(TelemetryState *state) {
    TelemetryBrewLifecycleInput event = {};
    uint64_t request_us, admission_us, start_us;
    portENTER_CRITICAL(&s_lock);
    if (!s_native_request_snapshot.valid || !s_native_request_snapshot.recording_update_pending) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    s_native_request_snapshot.recording_update_pending = 0;
    request_us = s_native_request_snapshot.requested_us;
    admission_us = s_native_request_snapshot.admission_us;
    start_us = s_native_request_snapshot.execution_start_us;
    memcpy(event.provisional_shot_id, s_native_request_snapshot.shot_id, sizeof(event.provisional_shot_id));
    portEXIT_CRITICAL(&s_lock);
    if (state->native_shot_timer_owned &&
        strcmp(state->native_shot_id, event.provisional_shot_id) == 0) return;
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
