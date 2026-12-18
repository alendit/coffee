#pragma once

#include "recipe_book.h"

class ShotRecipes;
struct PumpOwner;
static_assert(COFFEE_SHOT_STOP_REASON_BYTES == 64, "terminal reason ABI");

extern "C" {
#if defined(COFFEE_RECIPE_FIXTURE) && !defined(ESP_PLATFORM)
coffee_recipe_slot_t *coffee_recipes_seed_slot(ShotRecipes *, uint8_t);
coffee_recipe_status_t *coffee_recipes_seed_status(ShotRecipes *);
#endif
const coffee_recipe_slot_t *coffee_recipes_slot(const ShotRecipes *, uint8_t);
const coffee_recipe_status_t *coffee_recipes_status(const void *);
void coffee_recipes_select(ShotRecipes *, const coffee_shot_recipe_t *,
    const coffee_profile_program_t *, float);
bool coffee_cycle_event(CoffeeCycle *, coffee_brew_input_t *, void *,
    const coffee_recipe_event_t *, const coffee_shot_start_t *, bool,
    const coffee_profile_trace_entry_t *, const char *, const char *);
uint8_t coffee_recipes_offer(ShotRecipes *, coffee_recipe_event_t *, const char *);
bool coffee_recipes_ack(ShotRecipes *, const coffee_recipe_event_t *, bool);
uint8_t coffee_recipes_deferred(const ShotRecipes *, coffee_recipe_event_t *, char *, bool);
bool coffee_recipes_provisional(const ShotRecipes *, const coffee_recipe_event_t *, coffee_shot_start_t *);
bool coffee_recipes_start_matches(const ShotRecipes *, const coffee_recipe_event_t *);
bool coffee_recipes_update(ShotRecipes *, uint8_t);
void coffee_recipes_record(ShotRecipes *, PumpOwner *, coffee_shot_start_t *, uint64_t);
#ifndef ESP_PLATFORM
void coffee_recipes_publish(ShotRecipes *, const coffee_brew_pump_decision_status_t *, uint64_t, uint64_t);
#endif
void coffee_recipes_stopped(ShotRecipes *, uint64_t, const char *);
void coffee_recipes_trace(const ShotRecipes *, uint8_t, coffee_profile_trace_entry_t *);
void coffee_recipes_project(const ShotRecipes *, coffee_brew_runtime_snapshot_t *);
}

// Only the Rust owner can change a slot. The backing is zero-initialized once
// and never copied. The selected recipe may change during an active shot.
class alignas(8) ShotRecipes {
    unsigned char storage[COFFEE_BOOK_STORAGE_BYTES] = {};
public:
    ShotRecipes() = default;
    ShotRecipes(const ShotRecipes &) = delete;
    ShotRecipes &operator=(const ShotRecipes &) = delete;

#if defined(COFFEE_RECIPE_FIXTURE) && !defined(ESP_PLATFORM)
    coffee_recipe_slot_t &seed_selected() { return *coffee_recipes_seed_slot(this, 0); }
    coffee_recipe_slot_t &seed_requested() { return *coffee_recipes_seed_slot(this, 1); }
    coffee_recipe_slot_t &seed_live() { return *coffee_recipes_seed_slot(this, 2); }
    coffee_recipe_status_t &seed_status() { return *coffee_recipes_seed_status(this); }
#endif
    coffee_profile_trace_entry_t trace(uint8_t reason) const {
        coffee_profile_trace_entry_t out = {};
        coffee_recipes_trace(this, reason, &out);
        return out;
    }
    const coffee_recipe_slot_t &selected() const { return *coffee_recipes_slot(this, 0); }
    const coffee_recipe_slot_t &requested() const { return *coffee_recipes_slot(this, 1); }
    const coffee_recipe_slot_t &live() const { return *coffee_recipes_slot(this, 2); }
    const coffee_recipe_status_t &status() const { return *coffee_recipes_status(storage); }
};
