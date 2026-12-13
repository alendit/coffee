#pragma once

#include "data_plane.h"

// Passed once to the storage task. Queries, recipe loads and close fitting
// run serially and reuse the same PSRAM slot. JSON is a separate allocation
// so neither allocation needs a contiguous block large enough for both.
struct ShotStorage {
    coffee_shot_store_t db;
    uint64_t retry_at_us;
    char *json;
    union {
        coffee_shot_review_t review;
        struct {
            coffee_shot_recipe_t recipe;
            coffee_profile_program_t program;
        } selection;
        coffee_shot_recipe_page_t recipe_page;
        coffee_shot_record_t shot;
        coffee_shot_page_t shot_page;
        coffee_shot_statistics_page_t shot_statistics_page;
        coffee_shot_sample_page_t sample_page;
        coffee_shot_scale_page_t scale_page;
        coffee_shot_pressure_page_t pressure_page;
        coffee_pump_flow_debug_page_t flow_debug_page;
        coffee_stop_learning_state_t stop_learning;
        coffee_temperature_learning_state_t temperature_learning;
        struct {
            coffee_temperature_model_fit_workspace_t workspace;
            coffee_shot_sample_page_t sample_page;
            coffee_temperature_model_fit_t fit;
            coffee_temperature_model_fit_t best;
            coffee_temperature_model_fit_t candidate;
            coffee_temperature_learning_state_t learned;
            coffee_temperature_learning_state_t prior;
            coffee_shot_record_t detail;
        } temperature_fit;
    } query;

    int read_selection() {
        auto &selected = query.selection;
        const int rc = coffee_shot_store_selected_recipe(&db, &selected.recipe);
        return rc == 0 ? coffee_shot_store_recipe_program(
            &db, &selected.recipe, &selected.program) : rc;
    }
};
