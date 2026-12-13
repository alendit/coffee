#pragma once

#include "data_plane.h"

// Published under the data-plane lock. The display and recorder read committed
// transitions without borrowing the brew task's mutable profile.
struct ShotProgress {
    coffee_brew_pump_decision_status_t decision = {};
    uint64_t shot_start_us = 0;
    uint32_t stage_start_ms[COFFEE_RECIPE_PROFILE_STAGES] = {};
    uint8_t entries = 0;
    uint64_t stopped_shot_us = 0;
    char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES] = {};

    void publish(const coffee_brew_pump_decision_status_t &status,
                 uint64_t start_us, uint64_t stage_us) {
        decision = status;
        if (!status.profile_active) return;
        if (shot_start_us != start_us) {
            shot_start_us = start_us;
            entries = 1;
            stage_start_ms[0] = 0;
        }
        if (status.profile_stage == entries && entries < COFFEE_RECIPE_PROFILE_STAGES)
            stage_start_ms[entries++] = (stage_us - start_us) / 1000;
    }

    coffee_profile_trace_entry_t trace(uint8_t reason) const {
        coffee_profile_trace_entry_t entry = {};
        entry.stage = decision.profile_stage;
        entry.pump = decision.profile_pump;
        entry.target = decision.profile_target;
        entry.water_ml = decision.profile_water_ml;
        entry.reason = reason;
        return entry;
    }
};
