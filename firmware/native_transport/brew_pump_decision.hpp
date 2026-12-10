#ifndef COFFEE_BREW_PUMP_DECISION_HPP
#define COFFEE_BREW_PUMP_DECISION_HPP

#include "data_plane.h"
#include "pump_strength_state.hpp"
#include "brew_profile.hpp"

struct BrewPumpDecisionScratch {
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
    /* One shot identity/revision pair fences both fit and optional prior promotion. */
    uint32_t pending_completed_revision = UINT32_MAX;
    uint32_t pending_completed_model_revision = UINT32_MAX;
    bool flow_model_changed = false;
    /* A completed fit waits here until its pump shot has departed. */
    bool completed_fit_pending = false;
    bool pending_completed_manual_override = false;
    /* learning_prior contains the value for the same pending completion. */
    bool pending_learning_promoted = false;
    uint8_t flow_learning_manual_override = 0U;
    uint64_t flow_learning_shot_start_us = 0U;
    int8_t flow_debug_slot_index = -1;
    char flow_learning_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    char pending_completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
};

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
};

void __attribute__((noinline)) coffee_brew_pump_decision_calculate(
    BrewPumpDecisionScratch *state,
    const coffee_brew_runtime_snapshot_t *snapshot,
    BrewPumpDecisionResult *result);

#endif
