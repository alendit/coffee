#ifndef COFFEE_DISPLAY_STAGE_TARGETS_HPP
#define COFFEE_DISPLAY_STAGE_TARGETS_HPP

#include "display_model.h"
#include "brew_runtime.h"

// Keep goals on the shot clock. Only the plot adds the heat-loading interval.
static inline uint32_t display_stage_clock(uint32_t axis, float seconds, uint32_t entry) {
    if (axis != COFFEE_PROFILE_STAGE_TIME && axis != COFFEE_PROFILE_SHOT_TIME) return 0;
    const double end = seconds * 1000.0 + (axis == COFFEE_PROFILE_STAGE_TIME ? entry : 0);
    return end > 0 && end < UINT32_MAX ? (uint32_t)(end + .5) : 0;
}

static inline void display_stage_goal(coffee_display_frame_t &frame,
        const coffee_profile_stage_t &stage, uint16_t counted) {
    auto &goal = frame.goal;
    const unsigned index = frame.stage_entries - 1;
    const uint32_t entry = frame.stage_start_ms[index];
    if (stage.pump == COFFEE_PROFILE_PUMP_TIME) {
        // Only the selected, actually completed intervals count towards the
        // duration. A prior sensor exit can move this deadline in either direction.
        uint32_t used = 0;
        for (unsigned i = 0; i < index; ++i)
            if (counted & (1U << i))
                used += frame.stage_start_ms[i + 1] - frame.stage_start_ms[i];
        goal.value = stage.end;
        goal.target_ms = display_stage_clock(COFFEE_PROFILE_STAGE_TIME, stage.span, entry - used);
        if (goal.target_ms && goal.target_ms <= entry) {
            goal.target_ms = entry;
            frame.value[COFFEE_DISPLAY_FIELD_stage_fraction] = 1;
        } else if (goal.target_ms > entry && frame.stage_end_ms >= entry)
            frame.value[COFFEE_DISPLAY_FIELD_stage_fraction] =
                fmin(1, (double)(frame.stage_end_ms - entry) / (goal.target_ms - entry));
    } else if (stage.pump != COFFEE_PROFILE_PUMP_OFF) {
        const bool hold = stage.curve == COFFEE_PROFILE_CURVE_HOLD;
        goal.value = hold && stage.start_source != COFFEE_PROFILE_START_LITERAL ?
            frame.value[COFFEE_DISPLAY_FIELD_profile_target] : stage.end;
        if (!hold) goal.target_ms = display_stage_clock(stage.axis, stage.span, entry);
    }
    // A ramp can finish before the stage does. Sensor exits have no clock
    // prediction and an abort timeout is never a planned transition.
    for (unsigned i = 0; i < stage.exit_count; ++i) {
        const auto &rule = stage.exits[i];
        if (rule.action == COFFEE_PROFILE_ABORT || (rule.comparator != 0 && rule.comparator != 2)) continue;
        const uint32_t end = display_stage_clock(rule.axis, rule.value, entry);
        if (end && (!goal.exit_ms || end < goal.exit_ms)) goal.exit_ms = end;
    }
    if (goal.exit_ms == goal.target_ms) goal.exit_ms = 0;
}

static inline void display_brew_goal(coffee_display_frame_t &frame, const coffee_shot_recipe_t &recipe,
        const coffee_brew_request_snapshot_t &request, const coffee_brew_loading_t &loading,
        const coffee_profile_stage_t *stage, uint16_t counted) {
    auto &goal = frame.goal;
    goal = {0, 0, NAN, NAN};
    auto &fraction = frame.value[COFFEE_DISPLAY_FIELD_stage_fraction];
    if (frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 1) {
        fraction = NAN;
        goal.value = request.profile_entry_temperature_c > 0 ?
            request.profile_entry_temperature_c : request.target_temperature_c;
        if (!(goal.value > 0)) goal.value = NAN;
        if (!request.requested_us || request.requested_us != loading.requested_us) return;
        goal.value = loading.target_c;
        goal.projected_c = loading.projected_c;
        if (isfinite(loading.projected_c) && isfinite(loading.initial_c)) {
            if (loading.projected_c >= goal.value) fraction = 1;
            else if (goal.value > loading.initial_c)
                fraction = fmax(0, (loading.projected_c - loading.initial_c) / (goal.value - loading.initial_c));
        }
    } else if (!isfinite(frame.value[COFFEE_DISPLAY_FIELD_finishing_time])) {
        if (frame.stage_count) {
            if (stage && frame.stage_entries) display_stage_goal(frame, *stage, counted);
        } else if (isfinite(frame.value[COFFEE_DISPLAY_FIELD_brewing_time])) {
            const double before = frame.value[COFFEE_DISPLAY_FIELD_preinfusion_time];
            const uint32_t entry = isfinite(before) ? (uint32_t)(before * 1000 + .5) : 0;
            if (recipe.target_output_g > 0) goal.value = recipe.target_output_g;
            if (recipe.target_time_s > 0)
                goal.target_ms = display_stage_clock(COFFEE_PROFILE_STAGE_TIME, recipe.target_time_s, entry);
        } else if (recipe.preinfusion_enabled) {
            if (recipe.preinfusion_target_pressure_mbar > 0)
                goal.value = recipe.preinfusion_target_pressure_mbar / 1000.0f;
            if (frame.value[COFFEE_DISPLAY_FIELD_bloom] == 1 &&
                frame.bloom_start_ms >= frame.pump_start_ms && recipe.bloom_duration_s > 0)
                goal.exit_ms = display_stage_clock(COFFEE_PROFILE_STAGE_TIME,
                    recipe.bloom_duration_s, frame.bloom_start_ms - frame.pump_start_ms);
        }
    }
}
#endif
