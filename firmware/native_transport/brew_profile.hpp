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
    bool seed_pressure_from_calibration;
    float anchor, target, pressure_drive;
    uint64_t last_pressure_us;
    uint64_t shadow_pressure_us;
    float shadow_pressure_bar;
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

inline float brew_profile_value(const BrewProfileState &state,
        const BrewProfileObservation &input, uint32_t axis, uint32_t from_stage = 0) {
    switch (axis) {
        case COFFEE_PROFILE_STAGE_TIME:
            return brew_profile_seconds(state.stage_start_us, input.now_us);
        case COFFEE_PROFILE_SHOT_TIME:
            return brew_profile_seconds(state.shot_start_us, input.now_us);
        case COFFEE_PROFILE_STAGE_WATER:
            return state.shot_water_ml - state.stage_water_at_entry[state.stage];
        case COFFEE_PROFILE_SHOT_WATER:
            return state.shot_water_ml;
        case COFFEE_PROFILE_WATER_FROM_STAGE:
            return from_stage <= state.stage ?
                state.shot_water_ml - state.stage_water_at_entry[from_stage] : NAN;
        case COFFEE_PROFILE_PRESSURE: return input.pressure_bar;
        case COFFEE_PROFILE_WATER_FLOW: return input.water_ml_s;
        case COFFEE_PROFILE_CUP_WEIGHT: return input.cup_weight_g;
        case COFFEE_PROFILE_CUP_FLOW: return input.cup_flow_g_s;
        default: return NAN;
    }
}

inline bool brew_profile_matches(const coffee_profile_exit_t &rule, float value) {
    if (!isfinite(value)) return false;
    switch (rule.comparator) {
        case 0: return value >= rule.value;
        case 1: return value <= rule.value;
        case 2: return value > rule.value;
        case 3: return value < rule.value;
        default: return false;
    }
}

inline float brew_profile_actual(const coffee_profile_stage_t &stage,
                                 const BrewProfileObservation &input) {
    switch (stage.pump) {
        case COFFEE_PROFILE_PUMP_DRIVE: return input.drive_percent;
        case COFFEE_PROFILE_PUMP_WATER_FLOW: return input.water_ml_s;
        case COFFEE_PROFILE_PUMP_PRESSURE: return input.pressure_bar;
        default: return 0.0f;
    }
}

inline void brew_profile_enter(BrewProfileState &state,
        const coffee_profile_program_t &program, const BrewProfileObservation &input) {
    const coffee_profile_stage_t &stage = program.stages[state.stage];
    const float previous_target = state.target;
    state.stage_start_us = input.now_us;
    state.stage_water_at_entry[state.stage] = state.shot_water_ml;
    state.stage_actual_duration_us[state.stage] = 0;
    state.count_time_from_seconds = 0.0f;
    if (stage.pump == COFFEE_PROFILE_PUMP_TIME) {
        const uint16_t selected = program.count_time_from[state.stage];
        uint64_t selected_duration_us = 0;
        for (uint32_t index = 0; index < state.stage; ++index) {
            if (selected & (uint16_t)(1U << index))
                selected_duration_us += state.stage_actual_duration_us[index];
        }
        state.count_time_from_seconds = (float)selected_duration_us / 1000000.0f;
        state.time_priority.enter();
    }
    state.anchor = stage.start_source == COFFEE_PROFILE_START_ACTUAL ?
        brew_profile_actual(stage, input) :
        stage.start_source == COFFEE_PROFILE_START_PREVIOUS_COMMAND ? previous_target :
        stage.start;
    // Consecutive pressure stages start from the current drive, even if the
    // first fresh pressure sample arrives after the handoff.
    state.seed_pressure_from_calibration = stage.pump == COFFEE_PROFILE_PUMP_PRESSURE &&
        (state.stage == 0 || program.stages[state.stage - 1].pump != COFFEE_PROFILE_PUMP_PRESSURE);
    state.pressure_drive = input.drive_percent;
    state.last_pressure_us = 0;
    state.shadow_pressure_us = 0;
}

// Pure curve evaluation. Looking ahead cannot fire an exit or alter an anchor.
inline float brew_profile_curve(const coffee_profile_stage_t &stage, float anchor,
                                float position) {
    float fraction = position / stage.span;
    fraction = fminf(1.0f, fmaxf(0.0f, fraction));
    if (stage.curve == COFFEE_PROFILE_CURVE_EASE_OUT) {
        const float remain = 1.0f - fraction;
        fraction = 1.0f - remain * remain;
    } else if (stage.curve == COFFEE_PROFILE_CURVE_EASE_IN_OUT) {
        fraction = fraction * fraction * (3.0f - 2.0f * fraction);
    }
    return anchor + (stage.end - anchor) * fraction;
}

template <typename FlowAtDrive>
inline float brew_profile_target(BrewProfileState &state,
        const coffee_profile_stage_t &stage, const BrewProfileObservation &input,
        const FlowAtDrive &flow_at_drive) {
    if (stage.pump == COFFEE_PROFILE_PUMP_TIME)
        return state.time_priority.target(stage.end, stage.span,
            state.count_time_from_seconds +
                brew_profile_seconds(state.stage_start_us, input.now_us),
            input.cup_weight_g, flow_at_drive);
    const bool hold = stage.curve == COFFEE_PROFILE_CURVE_HOLD;
    if (hold && stage.start_source == COFFEE_PROFILE_START_LITERAL) return stage.end;
    if (!isfinite(state.anchor) && stage.start_source == COFFEE_PROFILE_START_ACTUAL)
        state.anchor = brew_profile_actual(stage, input);
    if (!isfinite(state.anchor)) return NAN;
    if (hold) return state.anchor;
    return brew_profile_curve(stage, state.anchor, brew_profile_value(state, input, stage.axis));
}

template <typename FlowAtDrive>
inline BrewProfileDecision brew_profile_step(const coffee_profile_program_t &program,
        BrewProfileState &state, const BrewProfileObservation &input,
        uint64_t shot_start_us, const FlowAtDrive &flow_at_drive) {
    if (state.shot_start_us == 0) {
        state.shot_start_us = shot_start_us;
        BrewProfileObservation entry = input;
        entry.now_us = shot_start_us;
        brew_profile_enter(state, program, entry);
        state.target = brew_profile_target(state, program.stages[0], entry, flow_at_drive);
    }
    if (input.water_sample_us != state.last_water_sample_us) {
        if (input.water_sample_us > state.last_water_sample_us &&
            state.last_water_sample_us != 0 && isfinite(state.last_water_ml_s) &&
            isfinite(input.water_ml_s) &&
            input.water_sample_us - state.last_water_sample_us <=
                COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US) {
            const float seconds = brew_profile_seconds(
                state.last_water_sample_us, input.water_sample_us);
            state.shot_water_ml += seconds * (input.water_ml_s + state.last_water_ml_s) * 0.5f;
        }
        state.last_water_sample_us = input.water_sample_us;
        state.last_water_ml_s = input.water_ml_s;
    }
    BrewProfileDecision decision = {};
    decision.stage = state.stage;
    decision.target = state.target;
    if (state.terminal) return decision;
    const coffee_profile_stage_t &active = program.stages[state.stage];
    for (unsigned scope = 0; scope < 2 && !decision.had_exit; ++scope) {
        const unsigned count = scope == 0 ? program.finish_count : active.exit_count;
        const coffee_profile_exit_t *rules = scope == 0 ? program.finish : active.exits;
        for (unsigned i = 0; i < count; ++i) {
            const auto &rule = rules[i];
            // The existing predictive stop owns whole-shot cup weight.
            if (scope == 0 && rule.axis == COFFEE_PROFILE_CUP_WEIGHT) continue;
            if (!brew_profile_matches(rule,
                    brew_profile_value(state, input, rule.axis, rule.from_stage))) continue;
            decision.had_exit = 1;
            decision.exit_stage = state.stage;
            decision.exit_rule = i;
            decision.exit_action = rule.action;
            decision.global_exit = scope == 0;
            break;
        }
    }
    if (decision.had_exit) {
        decision.exit_target = state.target;
        if (decision.exit_action == COFFEE_PROFILE_ADVANCE &&
            state.stage + 1U < program.stage_count) {
            state.stage_actual_duration_us[state.stage] = input.now_us >= state.stage_start_us ?
                input.now_us - state.stage_start_us : 0;
            ++state.stage;
            brew_profile_enter(state, program, input);
        } else {
            if (decision.exit_action == COFFEE_PROFILE_ADVANCE)
                decision.exit_action = COFFEE_PROFILE_FINISH;
            state.terminal = decision.exit_action;
            return decision;
        }
    }
    decision.stage = state.stage;
    state.target = brew_profile_target(state, program.stages[state.stage], input, flow_at_drive);
    decision.target = state.target;
    return decision;
}

#endif
