#ifndef COFFEE_BREW_PROFILE_HPP
#define COFFEE_BREW_PROFILE_HPP

#include "brew_time_priority.hpp"
#include "recipe_profile.h"
#include "pump_flow_controller.hpp"

#include <math.h>
#include <stdint.h>

struct BrewProfileObservation {
    uint64_t now_us;
    uint64_t water_sample_us;
    float pressure_bar, water_ml_s, cup_flow_g_s, cup_weight_g;
    float drive_percent;
};

struct BrewProfileState {
    uint64_t shot_start_us, stage_start_us, last_water_sample_us, last_scale_us;
    float shot_water_ml, last_water_ml_s;
    float stage_water_at_entry[COFFEE_RECIPE_PROFILE_STAGES];
    uint64_t stage_actual_duration_us[COFFEE_RECIPE_PROFILE_STAGES];
    float count_time_from_seconds;
    BrewTimePriority time_priority;
    bool seed_pressure_from_calibration, pressure_filling;
    float anchor, target, pressure_drive, last_pressure_bar;
    uint64_t last_pressure_us;
    uint32_t path_generation;
    uint8_t stage, terminal, pump_off, path_unavailable;
};

struct BrewProfileDecision {
    float target, exit_target;
    uint8_t stage, had_exit, exit_stage, exit_rule, exit_action, global_exit;
};

inline float brew_profile_seconds(uint64_t from_us, uint64_t now_us) {
    return now_us >= from_us ? (now_us - from_us) / 1000000.0f : 0.0f;
}

static_assert(sizeof(BrewProfileState) == 272 && offsetof(BrewProfileState, time_priority) == 236 &&
              offsetof(BrewProfileState, last_pressure_us) == 256 && offsetof(BrewProfileState, stage) == 268,
              "Rust profile state");
static_assert(sizeof(BrewProfileObservation) == 40 && sizeof(BrewProfileDecision) == 16,
              "Rust stage interface");

extern "C" {
float coffee_profile_value(const BrewProfileState &state, const BrewProfileObservation &input,
        uint32_t axis, uint32_t from_stage = 0);
void coffee_profile_step(const coffee_profile_program_t &program, BrewProfileState &state,
        const BrewProfileObservation &input, uint64_t shot_start_us,
        const coffee_pump_flow_model_t &model, float pressure_mbar, float exponent,
        float coefficient, BrewProfileDecision *decision);
}

#endif
