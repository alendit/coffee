#ifndef COFFEE_BREW_PUMP_DECISION_HPP
#define COFFEE_BREW_PUMP_DECISION_HPP

#include "data_plane.h"
#include "pump_strength_state.hpp"
#include "brew_profile.hpp"
#include "brew_owner.h"

extern "C" void coffee_pump_project(const coffee_pump_strength_state_t *,
    coffee_brew_runtime_snapshot_t *);

// A synchronous loan from coffee_brew_enter, valid only until coffee_brew_leave.
class ShotRecipes;
struct BrewObservationOwner;
struct coffee_brew_access_t {
    PumpOwner *owner;
    ShotRecipes *recipes;
    const coffee_shot_live_summary_t *live;
    const BrewObservationOwner *observations;
    const char *runtime;
    uint32_t *high_water;
    uint32_t *dropped;
};

#ifdef ESP_PLATFORM
struct alignas(8) BrewPumpDecisionScratch {
    uint8_t bytes[8776];
    BrewPumpDecisionScratch() = default;
    BrewPumpDecisionScratch(const BrewPumpDecisionScratch &) = delete;
    BrewPumpDecisionScratch &operator=(const BrewPumpDecisionScratch &) = delete;
};
#else
// The host replay and differential witnesses can inspect individual phases.
struct BrewPumpDecisionResult {
    coffee_brew_pump_decision_status_t status = {};
    coffee_pump_flow_debug_decision_t debug = {};
    coffee_profile_trace_entry_t profile_trace = {};
    char completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    uint32_t completed_revision = UINT32_MAX;
    uint32_t cancel_auto_stop_owner_id = 0U;
    char preinfusion_owner_clear_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    uint32_t preinfusion_owner_clear_generation = 0U;
    uint8_t preinfusion_changed = 0U;
    uint8_t preinfusion_owner_pump_enabled = 1U;
    uint8_t preinfusion_owner_clear = 0U;
    uint8_t debug_valid = 0U;
    uint8_t flow_candidate_valid = 0U;
    uint8_t learning_promoted = 0U;
    uint8_t completed_manual_override = 0U;
    uint8_t shot_started = 0U;
    uint8_t shot_ended = 0U;

    bool changes_pump() const {
        return shot_started || shot_ended || flow_candidate_valid || preinfusion_changed;
    }

    bool close_only() const {
        return shot_ended && !shot_started && !flow_candidate_valid &&
            !preinfusion_changed && !status.profile_active;
    }
};

// A rejected close can be retried. Keep the fit and its optional promotion
// tied to the original shot until the published pump has left that shot.
struct PendingFlowFit {
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    uint32_t revision = UINT32_MAX;
    uint32_t model_revision = UINT32_MAX;
    bool manual_override = false;
    bool promoted = false;

    bool active() const { return shot_id[0] != '\0'; }
    bool owns(const coffee_pump_strength_state_t &pump) const {
        return active() && pump.shot_active && strcmp(shot_id, pump.shot_id) == 0;
    }
    void disqualify() {
        manual_override = true;
        promoted = false;
    }
};

// The brew task owns the candidate, its input revisions and its result.
// Only prepare, revalidation and the field-wise commit touch shared pump state.
struct BrewPumpDecisionScratch {
    BrewPumpDecisionResult result = {};
    PendingFlowFit pending;
    coffee_shot_live_summary_t unrecorded_shot = {};
    coffee_brew_pump_measurements_t unrecorded_measurements = {};
    coffee_pump_strength_state_t candidate = {};
    coffee_pump_flow_model_t flow_model = {};
    coffee_pump_flow_learner_t flow_learner = {};
    coffee_pump_flow_learning_state_t learning_prior = {};
    coffee_pump_flow_learning_state_t promoted_scratch = {};
    coffee_pump_flow_shot_fit_t completed_fit_scratch = {};
    coffee_pump_flow_handoff_detector_t flow_handoff_detector = {};
    coffee_profile_program_t profile_program = {};
    BrewProfileState profile = {}, profile_candidate = {};
    uint32_t flow_model_revision_seen = UINT32_MAX;
    uint32_t flow_settings_revision_seen = UINT32_MAX;
    uint32_t flow_learning_revision = UINT32_MAX;
    uint32_t flow_learning_shot_revision = UINT32_MAX;
    bool flow_model_changed = false;
    uint8_t flow_learning_manual_override = 0U;
    uint64_t flow_learning_shot_start_us = 0U;
    int8_t flow_debug_slot_index = -1;
    char flow_learning_shot_id[COFFEE_SHOT_ID_BYTES] = {};

    void prepare(const coffee_pump_strength_state_t &pump,
                 const coffee_pump_flow_model_t &model, uint32_t model_revision,
                 const coffee_pump_flow_learning_state_t &prior);
    void retain_completion(const char *original_shot_id);
    bool apply_to(coffee_pump_strength_state_t &pump) const;
};

extern "C" void coffee_brew_pump_decision_calculate(
    BrewPumpDecisionScratch *state,
    const coffee_brew_runtime_snapshot_t *snapshot);

#endif
#endif
