#include "brew_pump_decision.hpp"

#include <cstdio>
#include <iostream>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    FILE *file = std::fopen(argv[1], "rb");
    if (!file) return 2;
    BrewPumpDecisionScratch owner = {};
    auto &program = owner.profile_program;
    const bool read = std::fread(&program, sizeof(program), 1, file) == 1;
    std::fclose(file);
    if (!read || !coffee_profile_program_valid(&program)) return 2;

    uint32_t stage, prior_drive;
    uint64_t stage_start, handoff, pressure_at;
    int32_t pressure;
    float previous_target;
    auto &pump = owner.candidate;
    coffee_pump_strength_init(&pump);
    coffee_pump_strength_worker_available(&pump, true, nullptr);
    auto &settings = pump.flow_settings;
    std::cin >> stage >> stage_start >> handoff >> pressure_at >> pressure >>
        prior_drive >> previous_target >> settings.max_pressure_mbar >>
        settings.drive_exponent >> settings.pressure_coefficient_per_bar;
    auto &model = owner.flow_model;
    for (auto &point : model.flow_cg_s) std::cin >> point;
    for (auto &point : model.pressure_mbar) std::cin >> point;
    if (!std::cin || stage >= program.stage_count - 1U || prior_drive > 100U ||
        stage_start > handoff || pressure_at > handoff) return 2;
    model.flow_valid = model.pressure_valid = 1;

    constexpr uint64_t shot_start = 1000000;
    coffee_brew_runtime_snapshot_t input = {};
    input.input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    input.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    input.shot_live.start_monotonic_us = shot_start;
    std::snprintf(input.shot_live.shot_id, sizeof(input.shot_live.shot_id), "replay");
    input.pump_recipe.valid = 1;
    input.pump_recipe.profile_kind = COFFEE_RECIPE_STAGES;
    input.pump_recipe.recipe_revision = 1;
    input.pump_recipe.pump_strength_percent = 100;
    std::snprintf(input.pump_recipe.recipe_id, sizeof(input.pump_recipe.recipe_id), "replay-profile");
    input.input.now_us = shot_start;
    BrewPumpDecisionResult result = {};
    coffee_brew_pump_decision_calculate(&owner, &input, &result);
    if (!result.shot_started) {
        std::fputs("Native pump decision did not admit the replay shot\n", stderr);
        return 2;
    }

    // Shot logs sample pump requests at interval close. Use the last request
    // as the acknowledged drive at the boundary for this replay.
    auto &profile = owner.profile_candidate;
    profile.stage = static_cast<uint8_t>(stage);
    profile.stage_start_us = shot_start + stage_start;
    profile.target = previous_target;
    profile.pressure_drive = static_cast<float>(prior_drive);
    profile.last_pressure_us = shot_start + pressure_at;
    pump.desired_percent = pump.acknowledged_percent = static_cast<uint8_t>(prior_drive);
    pump.acknowledged_valid = 1;

    input.input.now_us = shot_start + handoff;
    auto &measurement = input.pump_measurements;
    measurement.pressure_valid = measurement.pressure_fresh = 1;
    measurement.pressure_received_us = shot_start + pressure_at;
    measurement.filtered_pressure_mbar = pressure;
    measurement.pressure_sequence = 1;
    coffee_brew_pump_decision_calculate(&owner, &input, &result);
    if (result.status.profile_stage != stage + 1U ||
        result.status.profile_exit_stage != stage ||
        result.status.profile_exit != COFFEE_PROFILE_ADVANCE) {
        std::fputs("Recorded input did not reproduce the stage advance\n", stderr);
        return 1;
    }
    std::printf("%.3f %u\n", result.status.profile_target, pump.desired_percent);
}
