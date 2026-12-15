extern "C" bool coffee_data_plane_brew_lifecycle(
    uint8_t kind, uint64_t at_us, uint8_t terminal_status,
    uint8_t thermal_close_reason, const char *stop_reason) {
    if (at_us == 0 || kind < COFFEE_BREW_LIFECYCLE_REQUEST ||
        kind > COFFEE_BREW_LIFECYCLE_PUMP_ON) return false;
    const bool terminal = kind == COFFEE_BREW_LIFECYCLE_STOP ||
        kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP;
    if ((terminal && terminal_status != COFFEE_SHOT_COMPLETE &&
         terminal_status != COFFEE_SHOT_INTERRUPTED) ||
        (kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP &&
         terminal_status != COFFEE_SHOT_COMPLETE) ||
        (!terminal && (terminal_status != 0U ||
            thermal_close_reason != COFFEE_SHOT_THERMAL_CLOSE_NONE)) ||
        thermal_close_reason > COFFEE_SHOT_THERMAL_CLOSE_OWNER_REVOKED ||
        (terminal_status == COFFEE_SHOT_COMPLETE &&
            thermal_close_reason != COFFEE_SHOT_THERMAL_CLOSE_NONE)) return false;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_BREW_LIFECYCLE;
    auto &event = input.value.brew_lifecycle;
    event.kind = kind;
    event.terminal_status = terminal_status;
    event.thermal_close_reason = thermal_close_reason;
    event.at_us = at_us;
    if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
        uint8_t random_id[16] = {};
        static const char hex[] = "0123456789abcdef";
        esp_fill_random(random_id, sizeof(random_id));
        for (size_t i = 0; i < sizeof(random_id); ++i) {
            event.provisional_shot_id[i * 2U] = hex[random_id[i] >> 4];
            event.provisional_shot_id[i * 2U + 1U] = hex[random_id[i] & 0x0fU];
        }
    }
    bool track_terminal = terminal;
    if (terminal) {
        if (stop_reason != nullptr)
            coffee_text_copy(event.stop_reason,
                sizeof(event.stop_reason), stop_reason);
        portENTER_CRITICAL(&s_lock);
        if (s_recipes.request.requested_us <= at_us) {
            memcpy(event.provisional_shot_id, s_recipes.request.shot_id,
                   sizeof(event.provisional_shot_id));
            s_recipes.request.valid = 0U;
        }
        if (s_pending_brew_terminal_state != kPendingBrewTerminalEmpty) {
            if (s_pending_brew_terminal.same_terminal(event)) {
                portEXIT_CRITICAL(&s_lock);
                return true;
            }
            track_terminal = false;
        } else {
            s_pending_brew_terminal = event;
            s_pending_brew_terminal_state = kPendingBrewTerminalQueued;
        }
        portEXIT_CRITICAL(&s_lock);
    } else {
        portENTER_CRITICAL(&s_lock);
        if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
            if (!s_recipes.begin(at_us, event.provisional_shot_id)) {
                portEXIT_CRITICAL(&s_lock);
                return false;
            }
        } else if (kind == COFFEE_BREW_LIFECYCLE_ADMISSION ||
                   kind == COFFEE_BREW_LIFECYCLE_START) {
            auto &request = s_recipes.request;
            if (!request.valid || at_us < request.requested_us) {
                portEXIT_CRITICAL(&s_lock);
                return false;
            }
            if (kind == COFFEE_BREW_LIFECYCLE_ADMISSION) request.admission_us = at_us;
            else request.execution_start_us = at_us;
        } else if (kind == COFFEE_BREW_LIFECYCLE_PUMP_ON) {
            event.pump_on = s_progress.trace(COFFEE_PROFILE_TRACE_PUMP_ON);
        }
        memcpy(event.provisional_shot_id,
               s_recipes.request.shot_id, sizeof(event.provisional_shot_id));
        portEXIT_CRITICAL(&s_lock);
    }
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    const bool queued = queue && xQueueSend(queue, &input, 0) == pdTRUE;
    if (!queued && terminal) {
        if (!track_terminal) return false;
        portENTER_CRITICAL(&s_lock);
        const bool retained = s_pending_brew_terminal_state != kPendingBrewTerminalEmpty &&
            s_pending_brew_terminal.same_terminal(event);
        if (retained) s_pending_brew_terminal_state = kPendingBrewTerminalDeferred;
        portEXIT_CRITICAL(&s_lock);
        return retained;
    }
    const uint32_t depth = queued ? uxQueueMessagesWaiting(queue) : 0;
    portENTER_CRITICAL(&s_lock);
    auto &request = s_recipes.request;
    if (kind == COFFEE_BREW_LIFECYCLE_CANCEL && request.valid &&
        at_us >= request.requested_us) s_recipes.cancel();
    if (!queued) {
        if (request.valid && (kind == COFFEE_BREW_LIFECYCLE_REQUEST ||
            kind == COFFEE_BREW_LIFECYCLE_ADMISSION || kind == COFFEE_BREW_LIFECYCLE_START))
            request.recording_update_pending = 1U;
        if (s_shot_admission_dropped != UINT32_MAX) ++s_shot_admission_dropped;
    } else if (depth > s_telemetry_high_water) s_telemetry_high_water = depth;
    portEXIT_CRITICAL(&s_lock);
    coffee_data_plane_control_owner_wake();
    return true;
}

struct BrewDecisionContext {
    BrewPumpDecisionScratch *owner;
    const coffee_brew_runtime_snapshot_t *snapshot;
    bool notify_worker;
    bool flow_learning_completed;
};

static void brew_enter(void *) { portENTER_CRITICAL(&s_lock); }
static void brew_leave(void *) { portEXIT_CRITICAL(&s_lock); }

static void brew_fence_locked(coffee_brew_fence_t *out) {
    out->generation = s_brew_pump_command_generation;
    out->flow_revision = s_pump_strength.flow_revision;
    out->model_revision = s_pump_flow_model_revision;
    out->desired_generation = s_pump_strength.desired_generation;
    out->active_override = s_pump_strength.active_override;
    out->shot_active = s_pump_strength.shot_active;
    memcpy(out->shot_id, s_pump_strength.shot_id, sizeof(out->shot_id));
}

static void brew_prepare_locked(void *context, coffee_brew_fence_t *out) {
    auto &ctx = *static_cast<BrewDecisionContext *>(context);
    auto *owner = ctx.owner;
    const auto *snapshot = ctx.snapshot;
    const bool executing = snapshot->native_request.valid &&
        snapshot->native_request.execution_start_us != 0U;
    if ((executing || snapshot->shot_live.phase == COFFEE_SHOT_LIVE_MACHINE) &&
        (!s_pump_strength.shot_active || (executing &&
         strcmp(s_pump_strength.shot_id, snapshot->native_request.shot_id) != 0))) {
        coffee_pump_strength_interface_preempt_for_shot(&s_pump_strength);
        if (executing) s_pump_auto_stop_handoff = {};
        if (executing && strcmp(s_recipes.request.shot_id, snapshot->native_request.shot_id) == 0)
            owner->profile_program = s_recipes.requested.program;
        else if (s_recipes.live.program.version != 0 && s_recipes.live_valid &&
            strcmp(snapshot->shot_live.shot_id, s_status.shot_live.shot_id) == 0)
            owner->profile_program = s_recipes.live.program;
        else owner->profile_program.version = 0;
    }
    owner->prepare(s_pump_strength,
                   s_pump_flow_model, s_pump_flow_model_revision, s_pump_flow_learning_state);
    brew_fence_locked(out);
    out->request_valid = snapshot->native_request.valid;
    out->requested_us = snapshot->native_request.requested_us;
}

static bool brew_calculate(void *context, const char *original_shot_id) {
    auto &ctx = *static_cast<BrewDecisionContext *>(context);
    auto *owner = ctx.owner;
    const auto *snapshot = ctx.snapshot;
    const bool debug_shot_ended = owner->flow_learning_shot_id[0] != '\0' &&
        (snapshot->shot_live.phase != COFFEE_SHOT_LIVE_MACHINE ||
         strcmp(owner->flow_learning_shot_id,
                snapshot->shot_live.shot_id) != 0) &&
        (!snapshot->pump_measurements.auto_stop_pending ||
         snapshot->pump_measurements.auto_stop_complete);
    if (debug_shot_ended)
        flow_debug_capture_finish(owner, owner->flow_learning_shot_id,
            owner->candidate.flow_revision, owner->flow_model_revision_seen,
            owner->flow_learning_shot_start_us,
            snapshot->input.now_us, &owner->candidate.flow_settings,
            &owner->flow_model, &owner->flow_learner.candidate);

    coffee_brew_pump_decision_calculate(owner, snapshot);
    owner->retain_completion(original_shot_id);
    auto &result = owner->result;
    if (result.shot_started && owner->flow_debug_slot_index < 0)
        flow_debug_capture_begin(owner, &owner->candidate,
            &owner->flow_model, &owner->learning_prior,
            owner->flow_model_revision_seen,
            owner->flow_learning_shot_start_us, snapshot->input.now_us);
    return result.changes_pump();
}

static bool brew_observe_locked(void *context, coffee_brew_fence_t *out) {
    auto &ctx = *static_cast<BrewDecisionContext *>(context);
    auto &pending = ctx.owner->pending;
    // Keep an intervening manual override attached to a retried fit.
    if (s_pump_strength.active_override && pending.owns(s_pump_strength))
        pending.disqualify();
    brew_fence_locked(out);
    out->request_valid = s_recipes.request.valid;
    out->requested_us = s_recipes.request.requested_us;
    const auto *snapshot = ctx.snapshot;
    return ctx.owner->result.close_only() ?
        s_brew_observations.matches_current_shot_close_locked(s_status, snapshot) :
        s_brew_observations.matches_current_locked(s_status, snapshot);
}

static void brew_publish_locked(void *context) {
    auto &ctx = *static_cast<BrewDecisionContext *>(context);
    auto *owner = ctx.owner;
    auto &result = owner->result;
    if (result.changes_pump()) {
        ctx.notify_worker = owner->apply_to(s_pump_strength);
        const auto &profile = owner->profile_candidate;
        s_progress.publish(result.status, profile.shot_start_us, profile.stage_start_us);
    }
    auto &pending = owner->pending;
    if (pending.active() && !pending.owns(s_pump_strength) &&
        pending.revision == s_pump_strength.flow_revision &&
        pending.model_revision == s_pump_flow_model_revision) {
        if (pending.promoted) s_pump_flow_learning_state = owner->learning_prior;
        memcpy(s_pump_flow_learning_completed_shot_id, pending.shot_id,
               sizeof(s_pump_flow_learning_completed_shot_id));
        s_pump_flow_learning_completed_revision = pending.revision;
        if (pending.manual_override)
            memset(&s_pump_flow_completed_fit, 0, sizeof(s_pump_flow_completed_fit));
        else s_pump_flow_completed_fit = owner->completed_fit_scratch;
        s_control_owner_wake_reasons |= COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING;
        ctx.flow_learning_completed = true;
        pending = {};
    }
    if (result.cancel_auto_stop_owner_id != 0U &&
        s_pump_auto_stop_handoff.pending &&
        s_pump_auto_stop_handoff.owner_id ==
            result.cancel_auto_stop_owner_id)
        s_pump_auto_stop_handoff = {};
}

extern "C" bool coffee_data_plane_brew_pump_decision_step(void *scratch,
    const coffee_brew_runtime_snapshot_t *snapshot,
    coffee_brew_pump_decision_status_t *status) {
    if (scratch == nullptr || snapshot == nullptr || status == nullptr) return false;
    static const coffee_brew_transaction_t ops = {
        brew_enter, brew_leave,
        brew_prepare_locked, brew_calculate, brew_observe_locked, brew_publish_locked,
    };
    auto *owner = static_cast<BrewPumpDecisionScratch *>(scratch);
    BrewDecisionContext ctx{owner, snapshot, false, false};
    if (!coffee_brew_decide(&ctx, &ops)) return false;
    auto &result = owner->result;
    bool notify_worker = ctx.notify_worker;
    const bool committed = result.changes_pump();
    if (ctx.flow_learning_completed) coffee_data_plane_control_owner_wake();
    if (committed && result.status.profile_active) {
        owner->profile_candidate.pump_off = result.status.profile_pump == COFFEE_PROFILE_PUMP_OFF ||
            owner->candidate.desired_percent == 0U;
        owner->profile = owner->profile_candidate;
        if (result.profile_trace.reason != 0U && s_telemetry_queue != nullptr) {
            TelemetryInput input = {};
            input.kind = TELEMETRY_INPUT_BREW_PROFILE;
            input.value.brew_profile.at_us = snapshot->input.now_us;
            memcpy(input.value.brew_profile.shot_id, owner->candidate.shot_id,
                   sizeof(input.value.brew_profile.shot_id));
            input.value.brew_profile.entry = result.profile_trace;
            (void)xQueueSend(s_telemetry_queue, &input, 0);
        }
    } else if (committed && result.shot_ended && owner->profile.shot_start_us != 0) {
        owner->profile = {};
    }
    if (result.preinfusion_owner_clear)
        (void)coffee_uart_preinfusion_update(
            result.preinfusion_owner_clear_shot_id,
            result.preinfusion_owner_clear_generation, false, false);
    else if (result.preinfusion_changed && owner->candidate.shot_active &&
             owner->candidate.preinfusion.enabled) {
        const bool owner_ready = coffee_uart_preinfusion_update(
            owner->candidate.shot_id,
            owner->candidate.preinfusion.generation, true,
            result.preinfusion_owner_pump_enabled != 0U);
        if (!owner_ready && result.preinfusion_owner_pump_enabled) {
            (void)coffee_preinfusion_fail(
                &owner->candidate.preinfusion,
                COFFEE_PREINFUSION_FAILURE_CONTROL_CONFLICT);
            owner->candidate.desired_percent = 0U;
            owner->candidate.desired_valid = 1U;
            coffee_pump_strength_next_generation(
                &owner->candidate.desired_generation);
            portENTER_CRITICAL(&s_lock);
            if (s_pump_strength.shot_active &&
                strcmp(s_pump_strength.shot_id,
                       owner->candidate.shot_id) == 0) {
                s_pump_strength.preinfusion =
                    owner->candidate.preinfusion;
                s_pump_strength.desired_percent = 0U;
                s_pump_strength.desired_generation =
                    owner->candidate.desired_generation;
            }
            portEXIT_CRITICAL(&s_lock);
            notify_worker = true;
            result.status.preinfusion.failure_reason =
                COFFEE_PREINFUSION_FAILURE_CONTROL_CONFLICT;
            result.status.preinfusion.stop_request_failed =
                owner->candidate.preinfusion.stop_request_failed;
        }
    }
    if (result.cancel_auto_stop_owner_id != 0U)
        (void)coffee_uart_control_auto_stop_cancel(
            result.cancel_auto_stop_owner_id);
    if (result.debug_valid)
        flow_debug_capture_decision(owner->flow_debug_slot_index,
            &result.debug, owner->candidate.shot_id);
    if (notify_worker) pump_strength_notify_worker();
    *status = result.status;
    return true;
}

extern "C" void coffee_data_plane_brew_request_snapshot(
    coffee_brew_request_snapshot_t *request) {
    portENTER_CRITICAL(&s_lock);
    *request = s_recipes.request;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_data_plane_brew_runtime_snapshot(
    coffee_brew_runtime_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    memset(snapshot, 0, sizeof(*snapshot));
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.copy_runtime_projection_locked(s_status, snapshot);
    snapshot->machine_powered_at_us = s_machine_powered_at_us;
    snapshot->temperature_learning = s_temperature_learning_status;
    memcpy(snapshot->runtime_id, s_runtime_id,
           sizeof(snapshot->runtime_id) - 1U);
    snapshot->temperature_learning_reset_epoch =
        s_temperature_learning_reset_epoch;
    s_recipes.project(*snapshot);
    if (snapshot->pump_recipe.valid &&
        snapshot->pump_recipe.profile_kind == COFFEE_RECIPE_STAGES) {
        snapshot->pump_decision = s_progress.decision;
    } else {
        coffee_pump_preinfusion_snapshot(&s_pump_strength.preinfusion,
                                         &snapshot->pump_decision.preinfusion);
        snapshot->pump_decision.flow_ramp_complete = s_pump_strength.flow.ramp_complete;
        snapshot->pump_decision.flow_ramp_complete_us = s_pump_strength.flow.ramp_complete_us;
    }
    if (snapshot->native_request.valid) {
        snapshot->native_request.flow_ramp_complete =
            s_pump_strength.flow.ramp_complete;
        snapshot->native_request.flow_ramp_complete_us =
            s_pump_strength.flow.ramp_complete_us;
        snapshot->native_request.output_so_far_g =
            snapshot->native_request.execution_start_us == snapshot->shot_live.start_monotonic_us &&
            strcmp(snapshot->native_request.shot_id, snapshot->shot_live.shot_id) == 0 &&
            snapshot->shot_live.has_last_weight_delta &&
            snapshot->shot_live.last_weight_delta_cg > 0 ?
                (float)snapshot->shot_live.last_weight_delta_cg / 100.0f :
                0.0f;
    }
    if (s_pump_strength.shot_active &&
        s_pump_strength.preinfusion.phase == COFFEE_PREINFUSION_FAILED) {
        snapshot->preinfusion_failure_reason =
            s_pump_strength.preinfusion.failure_reason;
        snapshot->preinfusion_generation =
            s_pump_strength.preinfusion.generation;
        memcpy(snapshot->preinfusion_shot_id, s_pump_strength.shot_id,
               sizeof(snapshot->preinfusion_shot_id));
    }
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" uint32_t coffee_data_plane_temperature_learning_reset(
    const char *profile_key) {
    const size_t profile_length = profile_key == nullptr ? 0 :
        strnlen(profile_key, COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES);
    if (profile_length >= COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES) return 0;
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET;
    if (profile_key != nullptr)
        coffee_text_copy(request.payload.temperature_learning_profile_key,
            sizeof(request.payload.temperature_learning_profile_key), profile_key);
    portENTER_CRITICAL(&s_lock);
    if (++s_temperature_learning_reset_epoch == 0)
        s_temperature_learning_reset_epoch = 1;
    s_temperature_learning_reset_unresolved = true;
    s_temperature_learning_status.reset_epoch =
        s_temperature_learning_reset_epoch;
    s_temperature_learning_status.reset_pending = 1;
    s_temperature_learning_status.error[0] = '\0';
    s_temperature_learning_error[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    const uint32_t job_id = coffee_data_plane_shot_submit(&request);
    if (job_id == 0) {
        portENTER_CRITICAL(&s_lock);
        coffee_text_copy(s_temperature_learning_error,
            sizeof(s_temperature_learning_error), "temperature learning reset unavailable");
        coffee_text_copy(s_temperature_learning_status.error,
            sizeof(s_temperature_learning_status.error), "temperature learning reset unavailable");
        portEXIT_CRITICAL(&s_lock);
    }
    return job_id;
}

extern "C" bool coffee_data_plane_temperature_learning_status(
    coffee_temperature_learning_runtime_status_t *status) {
    if (status == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *status = s_temperature_learning_status;
    status->loaded = s_temperature_learning_loaded ? 1U : 0U;
    status->pending = s_temperature_learning_pending ? 1U : 0U;
    status->reset_pending = s_temperature_learning_reset_unresolved ? 1U : 0U;
    status->reset_epoch = s_temperature_learning_reset_epoch;
    // Both buffers have the same fixed size and the source is always terminated.
    // Keep this recurring snapshot copy out of the printf stack descent.
    memcpy(status->error, s_temperature_learning_error, sizeof(status->error));
    portEXIT_CRITICAL(&s_lock);
    return true;
}
