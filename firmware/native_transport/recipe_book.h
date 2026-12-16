#pragma once
#include "data_plane.h"

// Const projections valid only under the data-plane lock and until mutation.
typedef struct {
    coffee_shot_recipe_t recipe;
    coffee_profile_program_t program;
    float yield_g;
} coffee_recipe_slot_t;

typedef struct {
    coffee_brew_pump_decision_status_t decision;
    uint64_t shot_start_us;
    uint32_t stage_start_ms[COFFEE_RECIPE_PROFILE_STAGES];
    uint8_t entries;
    uint64_t stopped_shot_us;
    char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];
} coffee_recipe_progress_t;

typedef struct {
    coffee_recipe_progress_t progress;
    coffee_brew_request_snapshot_t request;
    uint8_t recording_pending;
    uint8_t live_valid;
} coffee_recipe_status_t;

#define COFFEE_BOOK_STORAGE_BYTES 9704
#define COFFEE_BOOK_INITIAL 1
#define COFFEE_BOOK_FINISH 2
#define COFFEE_BOOK_CLEAR_LIVE 3
#define COFFEE_BOOK_RECORDED 4
#define COFFEE_BOOK_RECOVER 5
