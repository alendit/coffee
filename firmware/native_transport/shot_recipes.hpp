#pragma once

#include "data_plane.h"

// Selection can change during extraction. Only a new request takes a copy.
// The recorder pins its own live recipe while the pump is active.
struct ShotRecipes {
    struct Slot {
        coffee_shot_recipe_t recipe = {};
        coffee_profile_program_t program = {};
        float yield_g = 0;

        void set(const coffee_shot_recipe_t &value,
                 const coffee_profile_program_t &stages, float target) {
            recipe = value;
            if (stages.version) program = stages;
            else program.version = 0;
            yield_g = target;
        }

        void unspecified() {
            memset(&recipe, 0, sizeof(recipe));
            memcpy(recipe.id, "unspecified", sizeof("unspecified"));
            memcpy(recipe.name, "Unspecified", sizeof("Unspecified"));
            recipe.revision = 1;
            recipe.pump_strength_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
            recipe.is_unspecified = 1;
            program.version = 0;
            yield_g = 0;
        }
    };

    Slot selected, requested, live;
    coffee_brew_request_snapshot_t request = {};
    // Recording and execution have different lifetimes. A terminal event
    // can end execution before telemetry has consumed the start.
    bool recording_pending = false;
    bool live_valid = false;

    bool begin(uint64_t at_us, const char (&id)[COFFEE_SHOT_ID_BYTES]) {
        if (request.valid) return false;
        requested.set(selected.recipe, selected.program, selected.yield_g);
        const auto &recipe = requested.recipe;
        request = {};
        request.valid = 1;
        request.requested_us = at_us;
        request.target_temperature_c = recipe.target_temperature_c;
        if (requested.program.version)
            request.profile_entry_temperature_c = requested.program.stages[0].temperature_c;
        request.target_flow_g_s = isfinite(recipe.target_output_g) &&
            isfinite(recipe.target_time_s) && recipe.target_time_s > 0.0f ?
            recipe.target_output_g / recipe.target_time_s : 0.0f;
        copy_targets(recipe, request);
        request.recipe_revision = recipe.revision;
        memcpy(request.recipe_id, recipe.id, sizeof(request.recipe_id));
        memcpy(request.shot_id, id, sizeof(request.shot_id));
        recording_pending = true;
        return true;
    }

    void cancel() {
        request = {};
        recording_pending = false;
    }

    void start_recording(coffee_shot_start_t &start, uint64_t at_us) {
        start.requested_monotonic_us = recording_pending ? request.requested_us : at_us;
        if (recording_pending && request.shot_id[0])
            memcpy(start.id, request.shot_id, sizeof(start.id));
        if (recording_pending && requested.recipe.id[0]) {
            live.set(requested.recipe, requested.program, requested.yield_g);
        } else if (!recording_pending && selected.recipe.id[0] &&
                   selected.recipe.profile_kind != COFFEE_RECIPE_STAGES) {
            live.recipe = selected.recipe;
            live.program.version = 0;
            live.yield_g = 0;
        } else {
            // A stock shot cannot execute the selected staged program.
            live.unspecified();
        }
        live_valid = true;
        memcpy(start.recipe_id, live.recipe.id, sizeof(start.recipe_id));
        start.recipe_id[sizeof(start.recipe_id) - 1] = '\0';
        start.recipe_revision = live.recipe.revision;
        start.preinfusion_enabled = live.recipe.preinfusion_enabled;
    }

    void project(coffee_brew_runtime_snapshot_t &out) const {
        out.selected_recipe_valid = selected.recipe.id[0] != '\0';
        out.selected_recipe_target_temperature_c = selected.recipe.target_temperature_c;
        out.native_request = request;
        auto &pump = out.pump_recipe;
        if (request.valid) {
            copy_targets(request, pump);
            pump.recipe_revision = request.recipe_revision;
            memcpy(pump.recipe_id, request.recipe_id, sizeof(pump.recipe_id));
            memcpy(pump.shot_id, request.shot_id, sizeof(pump.shot_id));
        } else if (live_valid) {
            copy_targets(live.recipe, pump);
            pump.recipe_revision = live.recipe.revision;
            memcpy(pump.recipe_id, live.recipe.id, sizeof(pump.recipe_id));
            memcpy(pump.shot_id, out.shot_live.shot_id, sizeof(pump.shot_id));
        } else return;
        pump.valid = 1;
        out.preinfusion_enabled = pump.preinfusion_enabled;
    }

private:
    template<class Source, class Target>
    static void copy_targets(const Source &from, Target &to) {
        to.profile_kind = from.profile_kind;
        to.preinfusion_enabled = from.preinfusion_enabled;
        to.preinfusion_start_percent = from.preinfusion_start_percent;
        to.pump_strength_percent = from.pump_strength_percent;
        to.preinfusion_target_pressure_mbar = from.preinfusion_target_pressure_mbar;
        to.target_time_s = from.target_time_s;
        to.target_output_g = from.target_output_g;
        to.bloom_duration_s = from.bloom_duration_s;
        to.pressurized_bloom_duration_s = from.pressurized_bloom_duration_s;
    }
};
