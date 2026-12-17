// Keep the detached telemetry publication separate from admission.
__attribute__((noinline))
void publish_shot_live_status(TelemetryState *state) {
    if (state == nullptr) return;
    auto &shot_live = state->live;
    coffee_shot_stop_scale_sample_t scale_sample = {};
    coffee_shot_backlog_t backlog = {};
    state->shot_recorder.live_summary(&shot_live, &scale_sample, &backlog);
    if (state->cleaning.active &&
        state->cleaning.preserve_previous_tail &&
        shot_live.phase != COFFEE_SHOT_LIVE_TAIL)
        state->cleaning.preserve_previous_tail = 0;

    const uint64_t captured_us = now_us();
    const bool machine_stop_observed =
        telemetry_machine_stop_observed(state, &shot_live);
    auto &pressure = state->flow_pressure_candidate;
    coffee_drive_telemetry_t pump = {};
    const uint64_t scale_publication_us =
        scale_sample.valid ? now_us() : 0U;

    portENTER_CRITICAL(&s_lock);
    pressure = s_pressure_status;
    auto run = s_brew_observations.drive_run_locked();
    run.observing = state->stop_input_run_active;
    run.observed_generation = state->stop_input_run_generation;
    run.observed_epoch = state->stop_input_lifecycle_epoch;
    run.native_timer = state->native_shot_timer_owned;
    run.at = captured_us;
    coffee_drive_telemetry(&s_pump, &s_recipes, &shot_live, &state->brew_input, &run, &pump);
    portEXIT_CRITICAL(&s_lock);

    coffee_pressure_status_refresh(&pressure, captured_us);
    if (pump.update_preinfusion) {
        state->shot_recorder.preinfusion_update(pump.recorded);
        state->shot_recorder.live_summary(&shot_live);
    }

    auto &prepared = state->stop;
    prepared = {};
    const bool prepared_ok = state->stop_input_run_active &&
        coffee_stop_input_build_snapshot(
            &prepared, state->stop_input_run_generation,
            state->stop_input_lifecycle_epoch,
            state->stop_input_admission_us, &state->brew_input, &shot_live,
            pump.target_valid, pump.target, scale_sample.valid != 0U,
            scale_sample.received_us, scale_sample.generation,
            scale_sample.sequence, scale_sample.address_type,
            scale_sample.address);
    if (prepared_ok) {
        prepared.profile_yield_requested = pump.profile_yield_requested;
        if (scale_sample.valid)
            prepared.shot_reported_flow_cg_s = scale_sample.reported_flow_cg_s;
    }

    portENTER_CRITICAL(&s_lock);
    BrewObservationPublicationChanges changes =
        s_brew_observations.publish_live_state_locked(s_status,
            state->brew_input,
            shot_live, captured_us, pressure, scale_sample,
            machine_stop_observed, pump.stop, pump.complete);
    s_status.scale_pending_capacity = COFFEE_SHOT_PENDING_SCALE_EVENTS;
    s_status.scale_pending_depth = backlog.scale_depth;
    s_status.scale_pending_high_water = backlog.scale_high_water;
    s_status.scale_pending_dropped = backlog.scale_dropped;
    s_status.pressure_pending_capacity = COFFEE_SHOT_PENDING_PRESSURE_EVENTS;
    s_status.pressure_pending_depth = backlog.pressure_depth;
    s_status.pressure_pending_high_water = backlog.pressure_high_water;
    s_status.pressure_pending_dropped = backlog.pressure_dropped;
    if (prepared_ok) {
        s_brew_observations.publish_stop_input_locked(&prepared,
            state->stop_input_run_generation,
            state->stop_input_lifecycle_epoch, scale_publication_us, &changes);
    }
    if (state->brew_input.timer_state == COFFEE_MACHINE_TIMER_CLEANING ||
        (!pump.shot_active && shot_live.phase != COFFEE_SHOT_LIVE_MACHINE)) {
        coffee_recipes_update(&s_recipes, COFFEE_BOOK_CLEAR_LIVE);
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
    const bool matching_preinfusion = current_shot && pump.shot_active &&
        strcmp(pump.shot_id, shot_live.shot_id) == 0 && pump.preinfusion_enabled;
    // Native START follows cleaning qualification, so there may never be a
    // provisional recorder shot. Wait for its pump owner before interpreting
    // preinfusion_enabled; the initial empty owner is not a no-preinfusion recipe.
    const bool native_start_qualified = current_shot &&
        state->native_shot_timer_owned &&
        state->native_shot_start_us == timer_shot_start_us;
    const bool timer_pump_ready = !native_start_qualified ||
        (pump.shot_active && strcmp(pump.shot_id, shot_live.shot_id) == 0);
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
