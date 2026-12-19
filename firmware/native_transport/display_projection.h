#pragma once

#include "display_model.h"
#include "brew_runtime.h"
#include "pressure_sensor.h"
#include "coffee_ble.h"

// Detached PSRAM backing in the single display task. The driver supplies
// snapshots and the clock. Rust updates the retained model and output frame.
typedef struct {
    coffee_display_model_t model;
    coffee_display_frame_t frame, previous_frame, context;
    coffee_machine_snapshot_t machine;
    coffee_brew_runtime_snapshot_t input;
    coffee_brew_status_t brew;
    coffee_pump_strength_status_t pump;
    coffee_pressure_status_t pressure;
    coffee_ble_output_stop_snapshot_t scale;
    coffee_shot_recipe_t recipe;
    coffee_profile_stage_t stage;
    uint64_t stage_shot_us;
    uint16_t counted;
    uint8_t stage_number;
    uint32_t pressure_generation, scale_epoch;
    uint64_t pressure_quality_us, graph_sequence;
} coffee_display_projection_t;

typedef struct {
    uint64_t stage_start_us;
    uint8_t entries, live_matches, bloom, wake;
    char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];
} coffee_display_transition_t;

#ifdef __cplusplus
extern "C" {
void coffee_display_recipe_locked(const ShotRecipes *, uint64_t,
    coffee_display_projection_t *, coffee_display_transition_t *);
bool coffee_display_unchanged(const coffee_display_projection_t *);
void coffee_display_remember(coffee_display_projection_t *);
bool coffee_display_observe(coffee_display_projection_t *, coffee_display_transition_t *, uint64_t);
bool coffee_display_project(coffee_display_projection_t *, const coffee_display_transition_t *,
    uint64_t, bool);
#ifndef ESP_PLATFORM
void coffee_display_brew_goal(coffee_display_frame_t *, const coffee_shot_recipe_t *,
    const coffee_brew_request_snapshot_t *, const coffee_brew_loading_t *,
    const coffee_profile_stage_t *, uint16_t);
#endif
}
#endif
