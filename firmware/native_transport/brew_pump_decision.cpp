#include "brew_pump_decision.hpp"

#include <math.h>
#include <string.h>

static void write_preinfusion_status(
        const coffee_preinfusion_controller_t *controller,
        coffee_shot_preinfusion_t *status) {
    if (controller == nullptr || status == nullptr) return;
    memset(status, 0, sizeof(*status));
    status->has_bloom_start_us = controller->bloom_start_us != 0U;
    status->has_bloom_end_us = controller->bloom_end_us != 0U;
    status->has_normal_brew_start_us =
        controller->normal_brew_start_us != 0U;
    status->failure_reason = controller->failure_reason;
    status->stop_request_failed = controller->stop_request_failed;
    status->bloom_start_us = controller->bloom_start_us;
    status->bloom_end_us = controller->bloom_end_us;
    status->normal_brew_start_us = controller->normal_brew_start_us;
}

static float pressure_tracking_drive(float &pressure_drive,
        uint64_t &last_pressure_us, const coffee_pump_flow_model_t *seed_model,
        float target_bar, float pressure_bar, uint64_t pressure_at_us,
        float initial_drive, float minimum_drive) {
    if (pressure_at_us == 0U) return initial_drive;
    if (last_pressure_us == 0U) {
        pressure_drive = initial_drive;
        if (seed_model) {
            const float seed = coffee_pump_flow_model_pressure_drive(
                seed_model, target_bar * 1000.0f);
            if (isfinite(seed)) pressure_drive = seed;
        }
        last_pressure_us = pressure_at_us;
    } else if (pressure_at_us > last_pressure_us) {
        const float seconds =
            brew_profile_seconds(last_pressure_us, pressure_at_us);
        pressure_drive += 12.0f * seconds * (target_bar - pressure_bar);
        last_pressure_us = pressure_at_us;
    }
    pressure_drive = coffee_pump_flow_clamp(pressure_drive, minimum_drive, 100.0f);
    return pressure_drive;
}

static float staged_drive(const coffee_profile_stage_t &stage,
        BrewProfileState &profile, const BrewProfileObservation &input,
        const coffee_brew_pump_measurements_t &measure,
        const coffee_pump_strength_state_t &pump,
        const coffee_pump_flow_model_t &model, float target) {
    if (stage.pump == COFFEE_PROFILE_PUMP_OFF) return 0.0f;
    if (!isfinite(target)) return pump.desired_percent;
    if (stage.pump == COFFEE_PROFILE_PUMP_DRIVE) return target;
    if (stage.pump == COFFEE_PROFILE_PUMP_TIME && target == 0.0f) return 0.0f;
    if (!isfinite(input.pressure_bar)) {
        profile.last_pressure_us = 0;
        return pump.desired_percent;
    }
    const float pressure_mbar = (float)measure.filtered_pressure_mbar;
    const auto &settings = pump.flow.settings;
    if (stage.pump == COFFEE_PROFILE_PUMP_WATER_FLOW ||
        stage.pump == COFFEE_PROFILE_PUMP_TIME) {
        if (target == 0.0f) return 0.0f;
        const float drive = coffee_pump_flow_model_target_drive(&model, target,
            pressure_mbar, settings.drive_exponent, settings.pressure_coefficient_per_bar);
        return isfinite(drive) ? drive : pump.desired_percent;
    }

    /* The target-pressure owner integrates new sensor observations and keeps
     * its sub-percent accumulator across quantized dimmer commands. */
    float drive = pressure_tracking_drive(profile.pressure_drive,
        profile.last_pressure_us, profile.seed_pressure_from_calibration ? &model : nullptr, target,
        input.pressure_bar, measure.pressure_received_us,
        isfinite(input.drive_percent) ? input.drive_percent :
            pump.desired_percent, 0.0f);
    profile.pressure_drive = drive;
    if (stage.limit_enabled) {
        const float ceiling = coffee_pump_flow_model_target_drive(&model, stage.limit,
            pressure_mbar, settings.drive_exponent, settings.pressure_coefficient_per_bar);
        if (!isfinite(ceiling)) return pump.desired_percent;
        drive = fminf(drive, ceiling);
    }
    profile.pressure_drive = coffee_pump_flow_clamp(drive, 0.0f, 100.0f);
    return profile.pressure_drive;
}

static void calculate_staged_shot(BrewPumpDecisionScratch *state,
        const coffee_brew_pump_measurements_t &measure, const coffee_shot_live_summary_t &shot,
        BrewPumpDecisionResult *result,
        bool pressure_is_fresh, uint64_t now_us) {
    auto &pump = state->candidate;
    auto &profile = state->profile_candidate;
    const auto &model = state->flow_model;
    const bool scale_fresh = measure.scale_valid && measure.scale_received_us != 0 &&
        now_us >= measure.scale_received_us &&
        now_us - measure.scale_received_us <= COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US;
    const auto &settings = pump.flow.settings;
    const float drive = pump.acknowledged_valid ? pump.acknowledged_percent : NAN;
    const float pressure_mbar = pressure_is_fresh ? (float)measure.filtered_pressure_mbar : NAN;
    const auto flow_at_drive = [&](float percent) {
        return coffee_pump_flow_model_predict(&model, percent, pressure_mbar,
            settings.drive_exponent, settings.pressure_coefficient_per_bar);
    };
    BrewProfileObservation observation = {};
    observation.now_us = now_us;
    observation.water_sample_us = pressure_is_fresh &&
        measure.pressure_received_us >= shot.start_monotonic_us ? measure.pressure_received_us : 0;
    observation.pressure_bar = pressure_mbar / 1000.0f;
    observation.water_ml_s = observation.water_sample_us == 0 ? NAN :
        profile.pump_off || drive == 0.0f ? 0.0f : !isfinite(drive) ? NAN :
        flow_at_drive(drive);
    observation.cup_flow_g_s = scale_fresh && measure.scale_flow_valid ?
        measure.reported_flow_cg_s / 100.0f : NAN;
    observation.cup_weight_g = scale_fresh && shot.scale_eligible && shot.has_last_weight_delta ?
        shot.last_weight_delta_cg / 100.0f : NAN;
    observation.drive_percent = drive;

    const BrewProfileDecision decision = brew_profile_step(
        state->profile_program, profile, observation, shot.start_monotonic_us, flow_at_drive);
    const auto &stage = state->profile_program.stages[decision.stage];
    auto &status = result->status;
    result->flow_candidate_valid = 1;
    status.profile_active = 1;
    status.profile_stage = decision.stage;
    status.profile_pump = stage.pump;
    status.profile_target = decision.target;
    // Time priority commands cup flow. Its yield goal belongs to this
    // stage and can differ from the recipe's overall output setting.
    status.profile_goal_g = stage.pump == COFFEE_PROFILE_PUMP_TIME ? stage.end : NAN;
    status.profile_fraction = NAN;
    status.profile_inlet_ml_s = observation.water_ml_s;
    if (stage.pump != COFFEE_PROFILE_PUMP_TIME && stage.curve != COFFEE_PROFILE_CURVE_HOLD &&
        stage.span > 0) {
        status.profile_fraction = brew_profile_value(profile, observation, stage.axis) / stage.span;
    } else if (stage.exit_count == 1 && stage.exits[0].action == COFFEE_PROFILE_ADVANCE &&
               stage.exits[0].comparator == 0) {
        const auto &exit = stage.exits[0];
        const float span = exit.value - (exit.axis == COFFEE_PROFILE_SHOT_TIME ?
            brew_profile_seconds(profile.shot_start_us, profile.stage_start_us) : 0);
        if (span > 0 && (exit.axis == COFFEE_PROFILE_SHOT_TIME || exit.axis == COFFEE_PROFILE_STAGE_TIME))
            status.profile_fraction = brew_profile_seconds(profile.stage_start_us, now_us) / span;
    }
    status.profile_temperature_c = stage.temperature_c;
    status.profile_water_ml = profile.shot_water_ml;
    status.profile_exit = decision.exit_action;
    status.profile_exit_stage = decision.exit_stage;
    status.profile_exit_rule = decision.exit_rule;
    status.profile_global_exit = decision.global_exit;
    status.profile_path_unavailable = profile.path_unavailable;
    if (decision.had_exit || result->shot_started) {
        auto &trace = result->profile_trace;
        trace.stage = decision.had_exit ? decision.exit_stage : decision.stage;
        trace.pump = state->profile_program.stages[trace.stage].pump;
        trace.reason = !decision.had_exit ? COFFEE_PROFILE_TRACE_ENTER : decision.global_exit ?
            COFFEE_PROFILE_TRACE_GLOBAL_EXIT : COFFEE_PROFILE_TRACE_STAGE_EXIT;
        trace.rule = decision.exit_rule;
        trace.action = decision.exit_action;
        trace.target = decision.had_exit ? decision.exit_target : decision.target;
        trace.water_ml = profile.shot_water_ml;
    }
    if (profile.terminal || measure.auto_stop_pending) return;

    /* Feed the stage request through the existing pressure guard and manual
     * arbitration. Flow and time stages can tighten the configured guard. */
    pump.flow.settings.max_pressure_mbar = pump.flow_settings.max_pressure_mbar;
    if ((stage.pump == COFFEE_PROFILE_PUMP_WATER_FLOW ||
         stage.pump == COFFEE_PROFILE_PUMP_TIME) && stage.limit_enabled) {
        const uint16_t requested_limit = (uint16_t)lroundf(stage.limit * 1000.0f);
        if (requested_limit < pump.flow.settings.max_pressure_mbar)
            pump.flow.settings.max_pressure_mbar = requested_limit;
    }
    const uint8_t previous = pump.desired_percent;
    if (!pump.active_override) pump.desired_percent = (uint8_t)lroundf(
        coffee_pump_flow_clamp(staged_drive(stage, profile, observation, measure, pump,
                                           model, decision.target), 0.0f, 100.0f));
    pump.flow.base_percent = pump.desired_percent;
    // The stage supplies a new request even during backoff. The guard must
    // start and release from that request, never the idle recipe percentage.
    pump.flow.output_percent = pump.desired_percent;
    pump.flow.drive_before_limiting = pump.desired_percent;
    const bool guard_enabled = stage.pump != COFFEE_PROFILE_PUMP_OFF;
    const uint32_t before_guard = pump.desired_generation;
    if (guard_enabled) {
        (void)coffee_pump_strength_flow_observe(&pump,
            false, 0, 0, 0, 0, false, false, 0, 0, 0, 0, now_us, 0,
            pressure_is_fresh, measure.filtered_pressure_mbar, &model,
            measure.pressure_sequence, measure.pressure_received_us, false, false, 0);
    }
    pump.flow.predicted_flow_g_s = observation.water_ml_s;
    pump.flow.last_sample_us = observation.water_sample_us;
    if (guard_enabled && isfinite(observation.water_ml_s))
        pump.flow.state = COFFEE_PUMP_FLOW_TRACKING;
    if (previous != pump.desired_percent && pump.desired_generation == before_guard)
        coffee_pump_strength_next_generation(&pump.desired_generation);
    status.profile_pump_on = stage.pump != COFFEE_PROFILE_PUMP_OFF && pump.desired_percent > 0U;
}

void __attribute__((noinline)) coffee_brew_pump_decision_calculate(
        BrewPumpDecisionScratch *state,
        const coffee_brew_runtime_snapshot_t *snapshot,
        BrewPumpDecisionResult *result) {
    if (state == nullptr || snapshot == nullptr || result == nullptr) return;
    memset(result, 0, sizeof(*result));
    result->completed_revision = UINT32_MAX;
    result->preinfusion_owner_pump_enabled = 1U;
    coffee_pump_strength_state_t &pump = state->candidate;
    const auto &request = snapshot->native_request;
    const auto *observed = &snapshot->shot_live;
    if (request.execution_start_us != 0U) {
        const bool same_recording = strcmp(observed->shot_id, request.shot_id) == 0;
        if ((request.valid && (!same_recording || observed->phase != COFFEE_SHOT_LIVE_MACHINE)) ||
            (!request.valid && same_recording && observed->phase == COFFEE_SHOT_LIVE_MACHINE)) {
            auto &unrecorded = state->unrecorded_shot;
            unrecorded = {};
            if (request.valid) {
                unrecorded.phase = COFFEE_SHOT_LIVE_MACHINE;
                unrecorded.start_monotonic_us = request.execution_start_us;
                memcpy(unrecorded.shot_id, request.shot_id, sizeof(unrecorded.shot_id));
            }
            observed = &unrecorded;
        }
    }
    const coffee_shot_live_summary_t &shot = *observed;
    const auto *measurements = &snapshot->pump_measurements;
    if (observed == &state->unrecorded_shot && request.valid) {
        state->unrecorded_measurements = *measurements;
        state->unrecorded_measurements.scale_valid = 0;
        state->unrecorded_measurements.scale_flow_valid = 0;
        state->unrecorded_measurements.machine_stop_observed = 0;
        state->unrecorded_measurements.auto_stop_pending = 0;
        measurements = &state->unrecorded_measurements;
    }
    const auto &measure = *measurements;
    const uint64_t now_us = snapshot->input.now_us != 0U ?
        snapshot->input.now_us : measure.captured_us;
    const bool pressure_is_fresh = measure.pressure_valid != 0U &&
        measure.pressure_fresh != 0U &&
        measure.pressure_received_us != 0U &&
        now_us >= measure.pressure_received_us &&
        now_us - measure.pressure_received_us <=
            COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US;
    const bool flow_model_changed = state->flow_model_changed;
    state->flow_model_changed = false;

    /* Finish an old owner identity before admitting the next shot. */
    const bool live_shot = shot.phase == COFFEE_SHOT_LIVE_MACHINE &&
        shot.shot_id[0] != '\0';
    const bool same_shot = pump.shot_active && live_shot &&
        strcmp(pump.shot_id, shot.shot_id) == 0;
    const bool cleaning = snapshot->input.timer_state ==
        COFFEE_MACHINE_TIMER_CLEANING;
    if (pump.shot_active && !same_shot) {
        if (pump.active_override && state->flow_learning_shot_id[0] != '\0' &&
            strcmp(state->flow_learning_shot_id, pump.shot_id) == 0)
            state->flow_learning_manual_override = 1U;
        const bool auto_stop_waiting = measure.auto_stop_pending &&
            !measure.auto_stop_complete && !cleaning;
        if (!auto_stop_waiting &&
            (cleaning || shot.phase != COFFEE_SHOT_LIVE_MACHINE || request.valid)) {
            const bool had_preinfusion = pump.preinfusion.enabled != 0U;
            memcpy(result->preinfusion_owner_clear_shot_id, pump.shot_id,
                   sizeof(result->preinfusion_owner_clear_shot_id));
            result->preinfusion_owner_clear_generation =
                pump.preinfusion.generation;
            result->preinfusion_owner_clear = had_preinfusion;
            const uint8_t end_percent = measure.auto_stop_pending &&
                    measure.auto_stop_complete && !cleaning ?
                pump.shot_recipe_percent : COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
            (void)coffee_pump_strength_end_shot(&pump, pump.shot_id,
                                                end_percent);
            result->shot_ended = 1U;
            if (measure.auto_stop_pending)
                result->cancel_auto_stop_owner_id =
                    measure.auto_stop_owner_id;
        }
    }

    const bool staged = snapshot->pump_recipe.profile_kind == COFFEE_RECIPE_STAGES;
    if (!pump.shot_active && live_shot && snapshot->pump_recipe.valid &&
        (!staged || state->profile_program.version == COFFEE_RECIPE_PROFILE_VERSION)) {
        const coffee_brew_pump_recipe_t *recipe = &snapshot->pump_recipe;
        const char *shot_id = recipe->shot_id[0] != '\0' ?
            recipe->shot_id : shot.shot_id;
        if (coffee_pump_strength_begin_shot(&pump, shot_id,
                recipe->recipe_id, recipe->recipe_revision,
                recipe->pump_strength_percent, recipe->target_output_g,
                recipe->target_time_s, recipe->preinfusion_enabled != 0U,
                recipe->preinfusion_start_percent,
                recipe->preinfusion_target_pressure_mbar,
                recipe->bloom_duration_s, shot.start_monotonic_us,
                recipe->pressurized_bloom_duration_s)) {
            result->shot_started = 1U;
            if (pump.preinfusion.enabled && recipe->pressurized_bloom_duration_s > 0.0f)
                pump.preinfusion.zero_flow_drive_percent =
                    coffee_pump_flow_model_zero_flow_drive(state->flow_model);
            if (staged) {
                state->profile_candidate = {};
                state->profile_candidate.path_generation = pump.desired_generation;
                pump.flow.enabled = 0;
            }
            result->preinfusion_changed =
                pump.preinfusion.enabled != 0U;
            if (pump.preinfusion.enabled &&
                (!measure.pressure_valid || !pressure_is_fresh ||
                 measure.pressure_received_us == 0U ||
                 now_us < measure.pressure_received_us)) {
                (void)coffee_preinfusion_fail(&pump.preinfusion,
                    COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE);
                pump.desired_percent = 0U;
                pump.desired_valid = 1U;
                coffee_pump_strength_next_generation(&pump.desired_generation);
                result->preinfusion_owner_pump_enabled = 0U;
                result->preinfusion_changed = 1U;
            }
        }
    }

    const bool stage_stop_edge = snapshot->input.brew_button != 0U &&
        snapshot->input.brew_rise_rx_us > shot.start_monotonic_us;
    if (staged && pump.shot_active && live_shot) {
        if (!measure.machine_stop_observed && !stage_stop_edge && !measure.auto_stop_pending)
            calculate_staged_shot(state, measure, shot, result, pressure_is_fresh, now_us);
        return;
    }

    const bool flow_shot_changed = !pump.shot_active ||
        strcmp(state->flow_learning_shot_id, pump.shot_id) != 0;
    const bool previous_learning_shot_ended =
        state->flow_learning_shot_id[0] != '\0' &&
        (!pump.shot_active ||
         strcmp(state->flow_learning_shot_id, pump.shot_id) != 0);
    if (previous_learning_shot_ended && state->flow_learner.updated_this_shot &&
        !state->flow_learning_manual_override &&
        state->flow_learning_revision == state->flow_learning_shot_revision &&
        pump.flow_revision == state->flow_learning_revision) {
        if (coffee_pump_flow_learner_promote(&state->flow_learner,
                &pump.flow_settings, &state->promoted_scratch) &&
            coffee_pump_strength_flow_learning_promote(&pump,
                state->flow_learning_shot_id, state->flow_learning_revision,
                state->flow_learning_shot_revision,
                &state->promoted_scratch)) {
            state->learning_prior = state->promoted_scratch;
            result->learning_promoted = 1U;
        }
    }
    if (previous_learning_shot_ended) {
        result->completed_manual_override =
            state->flow_learning_manual_override ? 1U : 0U;
        const bool same_pending_fit = state->completed_fit_pending &&
            state->pending_completed_revision ==
                state->flow_learning_revision &&
            strcmp(state->pending_completed_shot_id,
                   state->flow_learning_shot_id) == 0 &&
            !state->flow_learning_manual_override;
        if (!same_pending_fit) {
            memset(&state->completed_fit_scratch, 0,
                   sizeof(state->completed_fit_scratch));
            if (!state->flow_learning_manual_override &&
                state->flow_learning_revision ==
                    state->flow_learning_shot_revision &&
                pump.flow_revision == state->flow_learning_revision)
                state->completed_fit_scratch = state->flow_learner.shot_fit;
        }
        memcpy(result->completed_shot_id, state->flow_learning_shot_id,
               sizeof(result->completed_shot_id));
        result->completed_revision = state->flow_learning_revision;
    }

    if (flow_shot_changed) {
        if (pump.shot_active) {
            memcpy(state->flow_learning_shot_id, pump.shot_id,
                   sizeof(state->flow_learning_shot_id));
            state->flow_learning_revision = pump.flow_revision;
            state->flow_learning_shot_revision = pump.flow_shot_revision;
            state->flow_learning_manual_override = pump.active_override;
            state->flow_learning_shot_start_us = shot.start_monotonic_us;
        } else {
            state->flow_learning_shot_id[0] = '\0';
            state->flow_learning_revision = UINT32_MAX;
            state->flow_learning_shot_revision = UINT32_MAX;
            state->flow_learning_manual_override = 0U;
            state->flow_learning_shot_start_us = 0U;
        }
        coffee_pump_flow_handoff_reset(&state->flow_handoff_detector);
    }
    if (pump.shot_active && pump.active_override)
        state->flow_learning_manual_override = 1U;
    if (flow_model_changed || flow_shot_changed ||
        state->flow_settings_revision_seen != pump.flow_revision) {
        coffee_pump_flow_learner_reset(&state->flow_learner,
            pump.flow_revision, measure.scale_generation,
            shot.shot_scale_epoch, &state->learning_prior,
            &pump.flow_settings);
        state->flow_settings_revision_seen = pump.flow_revision;
    }

    const bool manual_stop_edge = snapshot->input.brew_button != 0U &&
        pump.shot_active && shot.start_monotonic_us != 0U &&
        snapshot->input.brew_rise_rx_us > shot.start_monotonic_us;
    const bool machine_stop_observed =
        measure.machine_stop_observed != 0U || manual_stop_edge;
    const bool flow_candidate_valid = pump.shot_active && live_shot &&
        !machine_stop_observed;
    result->flow_candidate_valid = flow_candidate_valid ? 1U : 0U;
    if (flow_candidate_valid) {
        if (!measure.auto_stop_pending && pump.preinfusion.enabled) {
            result->preinfusion_changed |=
                coffee_pump_strength_preinfusion_observe(&pump, now_us,
                    measure.pressure_valid != 0U,
                    pressure_is_fresh,
                    measure.filtered_pressure_mbar,
                    snapshot->pump_recipe.bloom_duration_s,
                    snapshot->pump_recipe.pressurized_bloom_duration_s) ? 1U : 0U;
            if (pump.preinfusion.phase ==
                    COFFEE_PREINFUSION_PRESSURIZED_BLOOM) {
                if (pressure_is_fresh &&
                    measure.pressure_received_us != 0U) {
                    const float target =
                        (float)pump.preinfusion.target_pressure_mbar / 1000.0f;
                    const float drive = pressure_tracking_drive(
                        pump.preinfusion.pressure_drive_percent,
                        pump.preinfusion.pressure_drive_at_us,
                        nullptr, target,
                        (float)measure.filtered_pressure_mbar / 1000.0f,
                        measure.pressure_received_us,
                        pump.preinfusion.zero_flow_drive_percent,
                        pump.preinfusion.zero_flow_drive_percent);
                    (void)coffee_pump_strength_preinfusion_set_drive(&pump,
                        (uint32_t)lroundf(drive));
                } else {
                    pump.preinfusion.pressure_drive_at_us = 0U;
                }
            }
            result->preinfusion_owner_pump_enabled =
                pump.preinfusion.phase != COFFEE_PREINFUSION_BLOOM &&
                pump.preinfusion.phase != COFFEE_PREINFUSION_FAILED;
        }
        const bool flow_allowed = !pump.preinfusion.enabled ||
            pump.preinfusion.phase == COFFEE_PREINFUSION_BREWING;
        bool ramp_complete = false;
        uint64_t handoff_us = 0U;
        if (!flow_allowed) {
            coffee_pump_flow_handoff_reset(&state->flow_handoff_detector);
            coffee_pump_flow_learner_reset(&state->flow_learner,
                pump.flow_revision, measure.scale_generation,
                shot.shot_scale_epoch, &state->learning_prior,
                &pump.flow_settings);
        } else {
            const uint64_t normal_brew_start_us =
                pump.preinfusion.enabled ?
                    pump.preinfusion.normal_brew_start_us :
                    shot.start_monotonic_us;
            ramp_complete = coffee_pump_flow_handoff_observe(
                &state->flow_handoff_detector, &pump.flow.settings,
                pump.flow.target_g_s, normal_brew_start_us, now_us,
                measure.pressure_sequence, measure.pressure_received_us,
                measure.filtered_pressure_mbar,
                measure.pressure_valid != 0U &&
                    pressure_is_fresh,
                measure.scale_valid != 0U,
                measure.scale_flow_valid != 0U,
                measure.scale_sequence, measure.scale_received_us,
                measure.reported_flow_cg_s, &handoff_us);
        }
        const uint32_t previous_scale_sequence =
            pump.flow.last_sample_sequence;
        const uint64_t previous_control_us = pump.flow.last_control_us;
        // The controller suppresses model drive selection while pressure limited.
        // Keep sub-OPV observations and debug capture eligible in that state.
        const bool normal_flow_allowed = !measure.auto_stop_pending && flow_allowed;
        (void)coffee_pump_strength_flow_observe(&pump,
            shot.has_cup_onset != 0U, shot.cup_onset_us,
            shot.scale_flow_epoch, shot.cup_onset_epoch,
            measure.scale_flow_epoch,
            measure.scale_valid != 0U, measure.scale_flow_valid != 0U,
            measure.scale_generation, measure.scale_sequence,
            measure.scale_received_us, measure.reported_flow_cg_s,
            now_us, shot.shot_scale_epoch,
            pressure_is_fresh,
            measure.filtered_pressure_mbar, &state->flow_model,
            measure.pressure_sequence, measure.pressure_received_us,
            ramp_complete, normal_flow_allowed, handoff_us);
        if (normal_flow_allowed) {
            const bool scale_sample_new = measure.scale_valid != 0U &&
                measure.scale_sequence != 0U &&
                measure.scale_sequence != previous_scale_sequence &&
                pump.flow.last_sample_sequence == measure.scale_sequence;
            const bool pressure_fresh = pressure_is_fresh;
            const bool learner_context_valid =
                !pump.active_override && flow_allowed &&
                pump.flow_revision == pump.flow_shot_revision &&
                shot.has_cup_onset && shot.cup_onset_us != 0U &&
                pump.acknowledged_valid && !pump.flow.epoch_invalidated &&
                coffee_pump_flow_model_valid(&state->flow_model);
            const bool pressure_context_valid =
                coffee_pump_flow_controller_learning_prediction_allowed(
                    &pump.flow, learner_context_valid,
                    measure.pressure_received_us) && pressure_fresh &&
                measure.pressure_received_us != 0U &&
                measure.pressure_sequence != 0U;
            const int32_t estimated_opv_mbar =
                coffee_pump_flow_model_estimated_opv_mbar(&state->flow_model);
            const int32_t opv_learning_threshold_mbar =
                estimated_opv_mbar > COFFEE_PUMP_FLOW_OPV_BACKOFF_MBAR ?
                    estimated_opv_mbar -
                        COFFEE_PUMP_FLOW_OPV_BACKOFF_MBAR : 0;
            const bool opv_limited_sample =
                opv_learning_threshold_mbar > 0 &&
                measure.filtered_pressure_mbar >=
                    opv_learning_threshold_mbar;
            const float acknowledged_free_flow = pressure_context_valid ?
                coffee_pump_flow_model_flow_at(&state->flow_model,
                    static_cast<float>(pump.acknowledged_percent)) : NAN;
            (void)coffee_pump_flow_learner_record_prediction(
                &state->flow_learner, acknowledged_free_flow,
                measure.filtered_pressure_mbar,
                measure.pressure_received_us, measure.pressure_sequence,
                pump.flow_revision, measure.scale_generation,
                shot.shot_scale_epoch, pressure_context_valid,
                ramp_complete, opv_limited_sample);
            if (scale_sample_new && shot.has_cup_onset &&
                shot.cup_onset_us != 0U) {
                const bool learner_sample_valid =
                    measure.scale_flow_valid != 0U &&
                    measure.scale_received_us != 0U &&
                    now_us >= measure.scale_received_us &&
                    now_us - measure.scale_received_us <=
                        COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US &&
                    pump.flow.learning_qualified &&
                    measure.scale_received_us >=
                        pump.flow.learning_qualified_us &&
                    learner_context_valid;
                const uint64_t minimum_source_us = shot.cup_onset_us +
                    COFFEE_PUMP_FLOW_LEARN_SOURCE_WARMUP_US;
                if (learner_sample_valid)
                    (void)coffee_pump_flow_error_observe(&pump.flow.error,
                        &state->flow_learner, &state->flow_model,
                        &pump.flow.settings, &state->learning_prior,
                        static_cast<float>(measure.reported_flow_cg_s) / 100.0f,
                        measure.scale_received_us, minimum_source_us,
                        opv_learning_threshold_mbar);
                (void)coffee_pump_flow_learner_update(
                    &state->flow_learner, &pump.flow.settings,
                    static_cast<float>(measure.reported_flow_cg_s) / 100.0f,
                    measure.scale_received_us, minimum_source_us,
                    opv_learning_threshold_mbar,
                    coffee_pump_flow_model_max_flow(&state->flow_model),
                    pump.flow_revision, measure.scale_generation,
                    shot.shot_scale_epoch, measure.scale_sequence,
                    learner_sample_valid, pump.active_override != 0U);
            }
            if (pump.flow.last_control_us != previous_control_us) {
                result->debug.decision_us = pump.flow.last_control_us;
                result->debug.pressure_sequence = measure.pressure_sequence;
                result->debug.scale_sequence = measure.scale_sequence;
                result->debug.independent_observations =
                    state->flow_learner.candidate.independent_observations;
                result->debug.pressure_received_us =
                    measure.pressure_received_us;
                result->debug.scale_received_us = measure.scale_received_us;
                result->debug.pressure_mbar =
                    measure.filtered_pressure_mbar;
                result->debug.reported_flow_cg_s =
                    measure.reported_flow_cg_s;
                result->debug.target_flow_g_s = pump.flow.target_g_s;
                result->debug.predicted_flow_g_s =
                    pump.flow.predicted_flow_g_s;
                result->debug.target_drive_percent =
                    pump.flow.target_drive_percent;
                result->debug.observed_prediction_error_g_s =
                    pump.flow.observed_flow_g_s - pump.flow.predicted_flow_g_s;
                result->debug.desired_percent = pump.desired_percent;
                result->debug.acknowledged_percent =
                    pump.acknowledged_percent;
                result->debug.flow_error_percent = pump.flow.flow_error_percent;
                if (pressure_is_fresh)
                    result->debug.flags |= COFFEE_PUMP_FLOW_DEBUG_PRESSURE_VALID;
                if (pump.flow.observed_valid)
                    result->debug.flags |= COFFEE_PUMP_FLOW_DEBUG_SCALE_VALID;
                if (pump.acknowledged_valid)
                    result->debug.flags |= COFFEE_PUMP_FLOW_DEBUG_ACKNOWLEDGED;
                if (ramp_complete)
                    result->debug.flags |= COFFEE_PUMP_FLOW_DEBUG_RAMP_COMPLETE;
                if (pump.flow.pressure_limited)
                    result->debug.flags |= COFFEE_PUMP_FLOW_DEBUG_PRESSURE_LIMITED;
                if (learner_context_valid && !opv_limited_sample)
                    result->debug.flags |=
                        COFFEE_PUMP_FLOW_DEBUG_LEARNING_CONTEXT_VALID;
                result->debug_valid = 1U;
            }
        }
    }

    result->preinfusion_changed |=
        pump.preinfusion.bloom_start_us != shot.preinfusion.bloom_start_us ||
        pump.preinfusion.bloom_end_us != shot.preinfusion.bloom_end_us ||
        pump.preinfusion.normal_brew_start_us !=
            shot.preinfusion.normal_brew_start_us ||
        pump.preinfusion.failure_reason != shot.preinfusion.failure_reason ||
        pump.preinfusion.stop_request_failed !=
            shot.preinfusion.stop_request_failed;
    result->preinfusion_owner_pump_enabled =
        pump.preinfusion.phase != COFFEE_PREINFUSION_BLOOM &&
        pump.preinfusion.phase != COFFEE_PREINFUSION_FAILED;
    write_preinfusion_status(&pump.preinfusion, &result->status.preinfusion);
    result->status.flow_ramp_complete = pump.flow.ramp_complete;
    result->status.flow_ramp_complete_us = pump.flow.ramp_complete_us;
}
