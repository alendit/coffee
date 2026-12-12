

// Keep these live-output snapshots out of telemetry_task's frame. Shot
// admission runs earlier in that task through publish_telemetry, so inlining
// this sequential follow-up would enlarge the connected-scale start path.
__attribute__((noinline))
void publish_shot_live_status(TelemetryState *state) {
    if (state == nullptr) return;
    coffee_shot_live_summary_t shot_live = {};
    state->cup.live_summary(&shot_live);
    state->shot_recorder.add_history(&shot_live);
    if (state->cleaning.active &&
        state->cleaning.preserve_previous_tail &&
        shot_live.phase != COFFEE_SHOT_LIVE_TAIL)
        state->cleaning.preserve_previous_tail = 0;

    coffee_shot_stop_scale_sample_t scale_sample = {};
    state->cup.stop_input_scale_sample(&scale_sample);
    const uint64_t captured_us = now_us();
    const bool machine_stop_observed =
        telemetry_machine_stop_observed(state, &shot_live);
    coffee_pressure_status_t pressure = {};
    coffee_preinfusion_controller_t preinfusion = {};
    char pump_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    bool pump_shot_active = false;
    bool preinfusion_enabled = false;
    PumpAutoStopHandoff auto_stop = {};
    bool auto_stop_complete = false;
    bool target_valid = false;
    bool profile_yield_requested = false;
    float target_output_g = 0.0f;
    const uint64_t scale_publication_us =
        scale_sample.valid ? now_us() : 0U;

    portENTER_CRITICAL(&s_lock);
    pressure = s_pressure_status;
    preinfusion = s_pump_strength.preinfusion;
    pump_shot_active = s_pump_strength.shot_active != 0U;
    preinfusion_enabled = preinfusion.enabled != 0U;
    memcpy(pump_shot_id, s_pump_strength.shot_id, sizeof(pump_shot_id));
    if (s_pump_auto_stop_handoff.pending) {
        auto_stop = s_pump_auto_stop_handoff;
        const bool same_stop_input_run = state->stop_input_run_active &&
            state->stop_input_run_generation == auto_stop.run_generation &&
            state->stop_input_lifecycle_epoch == auto_stop.lifecycle_epoch &&
            s_brew_observations.stop_input_run_matches_locked(
                auto_stop.run_generation, auto_stop.lifecycle_epoch);
        const uint64_t original_lcc_us = state->brew_input.original_lcc_rx_us;
        auto_stop_complete = same_stop_input_run &&
            state->brew_input.original_lcc_known &&
            original_lcc_us > auto_stop.admitted_us &&
            original_lcc_us <= captured_us &&
            captured_us - original_lcc_us <= COFFEE_BREW_MAX_INPUT_AGE_US &&
            !state->brew_input.original_pump &&
            !state->brew_input.original_valve;
    }
    if (state->native_shot_timer_owned) {
        const auto &request = s_native_request_snapshot;
        if (request.valid && request.execution_start_us == shot_live.start_monotonic_us &&
            strcmp(request.shot_id, shot_live.shot_id) == 0) {
            const bool stages = request.profile_kind == COFFEE_RECIPE_STAGES;
            target_output_g = stages ? s_request_profile_yield_g : request.target_output_g;
            target_valid = isfinite(target_output_g) && target_output_g > 0.0f;
            profile_yield_requested = stages && target_valid;
        }
    } else if (s_live_recipe_valid && shot_live.phase != COFFEE_SHOT_LIVE_IDLE) {
        target_output_g = s_live_recipe.profile_kind == COFFEE_RECIPE_STAGES ?
            s_live_profile_yield_g : s_live_recipe.target_output_g;
        target_valid = !s_live_recipe.is_unspecified &&
            isfinite(target_output_g) && target_output_g > 0.0f;
        profile_yield_requested = s_live_profile_yield_g > 0.0f;
    } else {
        profile_yield_requested = s_selected_profile_yield_g > 0.0f;
    }
    portEXIT_CRITICAL(&s_lock);

    coffee_pressure_status_refresh(&pressure, captured_us);
    coffee_shot_preinfusion_t recorded = {};
    recorded.has_bloom_start_us = preinfusion.bloom_start_us != 0U;
    recorded.has_bloom_end_us = preinfusion.bloom_end_us != 0U;
    recorded.has_normal_brew_start_us =
        preinfusion.normal_brew_start_us != 0U;
    recorded.failure_reason = preinfusion.failure_reason;
    recorded.stop_request_failed = preinfusion.stop_request_failed;
    recorded.bloom_start_us = preinfusion.bloom_start_us;
    recorded.bloom_end_us = preinfusion.bloom_end_us;
    recorded.normal_brew_start_us = preinfusion.normal_brew_start_us;
    if (pump_shot_active && preinfusion_enabled &&
        shot_live.phase == COFFEE_SHOT_LIVE_MACHINE &&
        strcmp(pump_shot_id, shot_live.shot_id) == 0 &&
        (recorded.bloom_start_us != shot_live.preinfusion.bloom_start_us ||
         recorded.bloom_end_us != shot_live.preinfusion.bloom_end_us ||
         recorded.normal_brew_start_us !=
             shot_live.preinfusion.normal_brew_start_us ||
         recorded.failure_reason != shot_live.preinfusion.failure_reason ||
         recorded.stop_request_failed !=
             shot_live.preinfusion.stop_request_failed)) {
        state->cup.preinfusion_update(recorded);
        state->cup.live_summary(&shot_live);
        state->shot_recorder.add_history(&shot_live);
    }

    coffee_stop_input_snapshot_t prepared = {};
    const bool prepared_ok = state->stop_input_run_active &&
        coffee_stop_input_build_snapshot(
            &prepared, state->stop_input_run_generation,
            state->stop_input_lifecycle_epoch,
            state->stop_input_admission_us, &state->brew_input, &shot_live,
            target_valid, target_output_g, scale_sample.valid != 0U,
            scale_sample.received_us, scale_sample.generation,
            scale_sample.sequence, scale_sample.address_type,
            scale_sample.address);
    if (prepared_ok) {
        prepared.profile_yield_requested = profile_yield_requested;
        if (scale_sample.valid)
            prepared.shot_reported_flow_cg_s = scale_sample.reported_flow_cg_s;
    }

    const uint32_t scale_pending_depth =
        state->shot_recorder.pending_scale_depth();
    const uint32_t scale_pending_high_water =
        state->shot_recorder.pending_scale_high_water();
    const uint32_t scale_pending_dropped =
        state->shot_recorder.pending_scale_dropped();
    const uint32_t pressure_pending_depth =
        state->shot_recorder.pending_pressure_depth();
    const uint32_t pressure_pending_high_water =
        state->shot_recorder.pending_pressure_high_water();
    const uint32_t pressure_pending_dropped =
        state->shot_recorder.pending_pressure_dropped();

    portENTER_CRITICAL(&s_lock);
    BrewObservationPublicationChanges changes =
        s_brew_observations.publish_live_state_locked(s_status,
            state->brew_input,
            shot_live, captured_us, pressure, scale_sample,
            machine_stop_observed, auto_stop, auto_stop_complete);
    s_status.scale_pending_capacity = COFFEE_SHOT_PENDING_SCALE_EVENTS;
    s_status.scale_pending_depth = scale_pending_depth;
    s_status.scale_pending_high_water = scale_pending_high_water;
    s_status.scale_pending_dropped = scale_pending_dropped;
    s_status.pressure_pending_capacity = COFFEE_SHOT_PENDING_PRESSURE_EVENTS;
    s_status.pressure_pending_depth = pressure_pending_depth;
    s_status.pressure_pending_high_water = pressure_pending_high_water;
    s_status.pressure_pending_dropped = pressure_pending_dropped;
    if (prepared_ok) {
        s_brew_observations.publish_stop_input_locked(&prepared,
            state->stop_input_run_generation,
            state->stop_input_lifecycle_epoch, scale_publication_us, &changes);
    }
    if (state->brew_input.timer_state == COFFEE_MACHINE_TIMER_CLEANING ||
        (!pump_shot_active && shot_live.phase != COFFEE_SHOT_LIVE_MACHINE)) {
        if (s_live_recipe_valid) {
            s_live_recipe_valid = false;
            memset(&s_live_recipe, 0, sizeof(s_live_recipe));
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (changes.observation_changed ||
        (changes.scale_changed &&
         (shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ||
          shot_live.phase == COFFEE_SHOT_LIVE_TAIL)))
        coffee_data_plane_control_owner_wake();

    const bool current_shot = shot_live.phase != COFFEE_SHOT_LIVE_IDLE;
    const char *timer_shot_id = current_shot ? shot_live.shot_id :
        (shot_live.completed.available ? shot_live.completed.shot_id : "");
    const uint64_t timer_shot_start_us = current_shot ?
        shot_live.start_monotonic_us : state->bookoo_timer_phase.shot_start_us;
    const uint64_t timer_machine_end_us = current_shot ?
        shot_live.machine_end_us : shot_live.completed.machine_end_us;
    const bool timer_has_machine_end = current_shot ?
        shot_live.has_machine_end != 0U :
        shot_live.completed.available && timer_machine_end_us != 0U;
    const bool matching_preinfusion = current_shot && pump_shot_active &&
        strcmp(pump_shot_id, shot_live.shot_id) == 0 && preinfusion_enabled;
    // Native START follows cleaning qualification, so there may never be a
    // provisional recorder shot. Wait for its pump owner before interpreting
    // preinfusion_enabled; the initial empty owner is not a no-preinfusion recipe.
    const bool native_start_qualified = current_shot &&
        state->native_shot_timer_owned &&
        state->native_shot_start_us == timer_shot_start_us;
    const bool timer_pump_ready = !native_start_qualified ||
        (pump_shot_active && strcmp(pump_shot_id, shot_live.shot_id) == 0);
    const uint64_t cleaning_brew_rise_us = state->cleaning.brew_rise_us;
    const bool cleaning_qualification_pending =
        cleaning_brew_rise_us != 0U && !state->cleaning.active;
    coffee_bookoo_timer_event_t timer_event = {};
    if (coffee_bookoo_timer_phase_observe(&state->bookoo_timer_phase,
            timer_shot_id, state->stop_input_lifecycle_epoch,
            current_shot && shot_live.phase == COFFEE_SHOT_LIVE_MACHINE &&
                !state->cleaning.active && timer_pump_ready,
            cleaning_qualification_pending, captured_us,
            timer_shot_start_us, matching_preinfusion,
            shot_live.preinfusion.failure_reason,
            shot_live.preinfusion.has_normal_brew_start_us != 0U,
            shot_live.preinfusion.normal_brew_start_us,
            timer_has_machine_end, timer_machine_end_us,
            native_start_qualified, &timer_event))
        (void)coffee_ble_brew_timer_event(&timer_event);
}
