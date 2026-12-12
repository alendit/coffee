#ifndef COFFEE_BREW_FLOW_OBSERVER_HPP
#define COFFEE_BREW_FLOW_OBSERVER_HPP

#include "brew_pump_decision.hpp"

// Both policies report physical observations to one learner. The observer
// never arbitrates pump requests or advances a recipe.
inline bool brew_flow_handoff(BrewPumpDecisionScratch *state,
        const coffee_brew_pump_measurements_t &measure, bool pressure_is_fresh,
        float target_g_s, uint64_t allowed_after_us, uint64_t now_us,
        uint64_t &handoff_us) {
    return coffee_pump_flow_handoff_observe(
        &state->flow_handoff_detector, &state->candidate.flow.settings,
        target_g_s, allowed_after_us, now_us,
        measure.pressure_sequence, measure.pressure_received_us,
        measure.filtered_pressure_mbar, pressure_is_fresh,
        measure.scale_valid, measure.scale_flow_valid,
        measure.scale_sequence, measure.scale_received_us,
        measure.reported_flow_cg_s, &handoff_us);
}

struct BrewStageSamples {
    bool scale_new;
    bool ramp_complete;
    uint64_t handoff_us;
};

inline BrewStageSamples brew_stage_samples(BrewPumpDecisionScratch *state,
        const coffee_brew_pump_measurements_t &measure, const coffee_shot_live_summary_t &shot,
        const coffee_profile_stage_t &stage, bool steady, float flow_target,
        bool pressure_is_fresh, uint64_t now_us) {
    auto &pump = state->candidate;
    auto &profile = state->profile_candidate;
    // A transient may cross the pressure threshold long before extraction.
    // Qualify a steady command again after a ramp, rest or scale reconnect.
    const bool current_scale = measure.scale_valid && measure.scale_flow_epoch != 0 &&
        measure.scale_flow_epoch == shot.scale_flow_epoch && shot.scale_eligible &&
        measure.scale_received_us != 0 && measure.scale_received_us <= now_us &&
        now_us - measure.scale_received_us <= COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US;
    const bool scale_changed = pump.flow.sample_seen &&
        (measure.scale_generation != pump.flow.last_sample_generation ||
         shot.scale_flow_epoch != pump.flow.last_sample_epoch);
    if (!steady || scale_changed || !current_scale) {
        coffee_pump_flow_handoff_reset(&state->flow_handoff_detector);
        coffee_pump_flow_reset_qualification(&pump.flow);
    }
    const bool scale_new = coffee_pump_flow_observe_scale(&pump.flow, profile.last_scale_us,
        shot.scale_flow_epoch, measure.scale_flow_epoch, current_scale, measure.scale_flow_valid,
        measure.scale_generation, measure.scale_sequence, measure.scale_received_us,
        measure.reported_flow_cg_s, now_us);
    uint64_t handoff_us = 0;
    const bool ramp_complete = steady && current_scale && brew_flow_handoff(state,
        measure, pressure_is_fresh, stage.pump == COFFEE_PROFILE_PUMP_TIME ?
        flow_target : NAN, profile.stage_start_us, now_us, handoff_us);
    return {scale_new, ramp_complete, handoff_us};
}

inline void brew_observe_flow(BrewPumpDecisionScratch *state,
        const coffee_brew_pump_measurements_t &measure, const coffee_shot_live_summary_t &shot,
        BrewPumpDecisionResult *result, bool pressure_is_fresh, uint64_t now_us,
        bool scale_sample_new, bool capture_decision) {
    auto &pump = state->candidate;
    const bool staged = result->status.profile_active;
    const bool ramp_complete = pump.flow.ramp_complete;
    const bool learner_context_valid =
        !pump.active_override && !state->flow_learning_manual_override &&
        pump.flow_revision == pump.flow_shot_revision &&
        shot.has_cup_onset && shot.cup_onset_us != 0U &&
        pump.acknowledged_valid && !pump.flow.epoch_invalidated &&
        coffee_pump_flow_model_valid(&state->flow_model);
    const bool pressure_context_valid =
        coffee_pump_flow_controller_learning_prediction_allowed(
            &pump.flow, learner_context_valid,
            measure.pressure_received_us) && pressure_is_fresh &&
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
    // A pressure-limited staged request is outside the chosen policy.
    // Keep an explicit barrier for every candidate delay through this interval.
    const bool excluded = opv_limited_sample || (staged && pump.flow.pressure_limited);
    const float acknowledged_free_flow = pressure_context_valid ?
        coffee_pump_flow_model_flow_at(&state->flow_model,
            static_cast<float>(pump.acknowledged_percent)) : NAN;
    (void)coffee_pump_flow_learner_record_prediction(
        &state->flow_learner, acknowledged_free_flow,
        measure.filtered_pressure_mbar,
        measure.pressure_received_us, measure.pressure_sequence,
        pump.flow_revision, measure.scale_generation,
        shot.shot_scale_epoch, pressure_context_valid,
        ramp_complete, excluded);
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
        if (learner_sample_valid && !staged)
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
    if (!capture_decision) return;
    result->debug.decision_us = staged ? now_us : pump.flow.last_control_us;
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
    result->debug.target_flow_g_s = !staged ? pump.flow.target_g_s :
        result->status.profile_pump == COFFEE_PROFILE_PUMP_WATER_FLOW ||
        result->status.profile_pump == COFFEE_PROFILE_PUMP_TIME ?
        result->status.profile_target : NAN;
    result->debug.predicted_flow_g_s =
        pump.flow.predicted_flow_g_s;
    result->debug.target_drive_percent =
        staged ? pump.flow.base_percent : pump.flow.target_drive_percent;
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
    if (pressure_context_valid && !excluded)
        result->debug.flags |=
            COFFEE_PUMP_FLOW_DEBUG_LEARNING_CONTEXT_VALID;
    result->debug_valid = 1U;
}

#endif
