#include "brew_pump_decision.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>

struct Shot {
    BrewPumpDecisionScratch owner = {};
    coffee_brew_runtime_snapshot_t input = {};

    explicit Shot(const coffee_profile_program_t &program) {
        owner.profile_program = program;
        coffee_pump_strength_init(&owner.candidate);
        coffee_pump_strength_worker_available(&owner.candidate, true, nullptr);
        owner.flow_model.flow_valid = owner.flow_model.pressure_valid = 1;
        for (unsigned i = 0; i < COFFEE_PUMP_FLOW_CALIBRATION_POINTS; ++i) {
            owner.flow_model.flow_cg_s[i] = (i + 1) * 140;
            owner.flow_model.pressure_mbar[i] = (i + 1) * 1000;
        }
        input.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
        input.shot_live.start_monotonic_us = 1000000ULL;
        input.input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
        input.pump_recipe.valid = 1;
        input.pump_recipe.profile_kind = COFFEE_RECIPE_STAGES;
        input.pump_recipe.recipe_revision = 1;
        strcpy(input.pump_recipe.recipe_id, "test-profile");
        strcpy(input.shot_live.shot_id, "one-shot");
    }

    void cup_output(float output_g, uint64_t shot_at_us) {
        auto &measurement = input.pump_measurements;
        measurement.scale_valid = 1;
        measurement.scale_received_us = input.shot_live.start_monotonic_us + shot_at_us;
        input.shot_live.scale_eligible = 1;
        input.shot_live.has_last_weight_delta = 1;
        input.shot_live.last_weight_delta_cg = (int32_t)lroundf(output_g * 100.0f);
    }

    BrewPumpDecisionResult step(uint64_t shot_at_us, int pressure_mbar,
            bool pressure_fresh = true, bool duplicate_pressure = false) {
        input.input.now_us = input.shot_live.start_monotonic_us + shot_at_us;
        auto &measurement = input.pump_measurements;
        measurement.captured_us = input.input.now_us;
        measurement.pressure_valid = 1;
        measurement.pressure_fresh = pressure_fresh;
        if (!duplicate_pressure) {
            measurement.pressure_received_us = input.input.now_us;
            measurement.filtered_pressure_mbar = pressure_mbar;
            ++measurement.pressure_sequence;
        }
        owner.profile_candidate = owner.profile;
        BrewPumpDecisionResult decision = {};
        coffee_brew_pump_decision_calculate(&owner, &input, &decision);
        owner.profile = owner.profile_candidate;
        // The host drives the dimmer receipt that the next control cycle sees.
        owner.candidate.acknowledged_valid = 1;
        owner.candidate.acknowledged_percent = owner.candidate.desired_percent;
        return decision;
    }
};

static void check_staged_backoff() {
    // The recipe's idle percentage is zero. On the recorded 8.86 bar
    // crossing that stale value overrode the running stage's request.
    coffee_profile_program_t program = {};
    program.version = COFFEE_RECIPE_PROFILE_VERSION;
    program.stage_count = 2;
    auto &drive = program.stages[0];
    drive.pump = COFFEE_PROFILE_PUMP_DRIVE;
    drive.end = 66;
    drive.exit_count = 1;
    drive.exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0, COFFEE_PROFILE_ADVANCE, 0, 0.6f};
    program.stages[1].pump = COFFEE_PROFILE_PUMP_DRIVE;
    program.stages[1].end = 40;
    assert(coffee_profile_program_valid(&program));
    Shot shot(program);
    auto &pump = shot.owner.candidate;
    shot.step(0, 7369);
    assert(pump.desired_percent == 66);
    shot.step(200000, 8860);
    assert(pump.flow.pressure_limited && pump.desired_percent == 65);
    shot.step(400000, 8900);
    assert(pump.desired_percent == 64);
    shot.step(700000, 6788);
    assert(!pump.flow.pressure_limited && pump.desired_percent == 40);
}

static void check_staged_learning(bool override_after_fit) {
    coffee_profile_program_t program = {};
    program.version = COFFEE_RECIPE_PROFILE_VERSION;
    program.stage_count = 2;
    auto &ramp = program.stages[0];
    ramp.pump = COFFEE_PROFILE_PUMP_PRESSURE;
    ramp.curve = COFFEE_PROFILE_CURVE_LINEAR;
    ramp.axis = COFFEE_PROFILE_STAGE_TIME;
    ramp.start = 2;
    ramp.end = 8;
    ramp.span = 12;
    ramp.exit_count = 1;
    ramp.exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0, COFFEE_PROFILE_ADVANCE, 0, 12};
    auto &extract = program.stages[1];
    extract.pump = COFFEE_PROFILE_PUMP_TIME;
    extract.axis = COFFEE_PROFILE_STAGE_TIME;
    extract.end = 36;
    extract.span = 40;
    assert(coffee_profile_program_valid(&program));
    Shot shot(program);
    auto &pump = shot.owner.candidate;
    auto &live = shot.input.shot_live;
    auto &sample = shot.input.pump_measurements;
    live.has_cup_onset = 1;
    live.cup_onset_us = live.start_monotonic_us;
    live.shot_scale_epoch = live.cup_onset_epoch = live.scale_flow_epoch = 1;
    sample.scale_flow_epoch = sample.scale_generation = 1;
    sample.scale_flow_valid = 1;
    sample.reported_flow_cg_s = 100;
    const auto &fit = shot.owner.flow_learner.shot_fit;
    unsigned before_limit = 0;
    for (unsigned tick = 0; tick <= 165; ++tick) {
        const uint64_t elapsed = tick * 200000ULL;
        shot.cup_output(tick * 0.15f, elapsed);
        ++sample.scale_sequence;
        sample.scale_received_us -= 50000;
        const auto result = shot.step(elapsed, tick == 105 ? 8900 : 5500);
        if (tick < 60) {
            assert(!pump.flow.learning_qualified && !fit.observations);
            continue;
        }
        assert(result.status.profile_stage == 1 && !pump.flow.enabled);
        if (tick == 61) assert(!pump.flow.learning_qualified);
        if (tick == 70) assert(pump.flow.learning_qualified && !fit.observations);
        if (tick == 104) {
            assert(fit.observations > 0);
            before_limit = fit.observations;
            const float expected = coffee_pump_flow_model_target_drive(&shot.owner.flow_model,
                result.status.profile_target, 5500, pump.flow.settings.drive_exponent,
                pump.flow.settings.pressure_coefficient_per_bar);
            assert(pump.desired_percent == lroundf(expected));
        }
        if (tick == 105) assert(pump.flow.pressure_limited);
        if (tick >= 105 && tick <= 131) assert(fit.observations == before_limit);
    }
    assert(fit.observations > before_limit);
    const unsigned accepted = fit.observations;
    pump.active_override = override_after_fit;
    live.phase = COFFEE_SHOT_LIVE_TAIL;
    const auto end = shot.step(33200000, 0);
    assert(end.shot_ended && !strcmp(end.completed_shot_id, "one-shot"));
    assert(shot.owner.completed_fit_scratch.observations == (override_after_fit ? 0 : accepted));
    assert(!shot.step(33400000, 0).completed_shot_id[0]);
}

static void check_blooming(const coffee_profile_program_t &program) {
    assert(coffee_profile_yield_target(&program) == 36.0f);
    Shot early(program);
    auto first = early.step(0, 2200);
    assert(first.shot_started && first.status.profile_stage == 0 &&
           first.status.profile_target == 4.0f);
    assert(early.owner.candidate.desired_percent > 0);
    early.step(100000, 7500, false);
    assert(early.owner.profile.stage == 0);
    auto bloom = early.step(200000, 7100);
    assert(bloom.status.profile_stage == 1 && bloom.status.profile_pump == COFFEE_PROFILE_PUMP_OFF);
    assert(bloom.profile_trace.reason == COFFEE_PROFILE_TRACE_STAGE_EXIT &&
           program.stages[0].exits[bloom.profile_trace.rule].axis == COFFEE_PROFILE_PRESSURE &&
           early.owner.candidate.desired_percent == 0);
    const auto ramp = early.step(300000, 500);
    assert(ramp.status.profile_stage == 2 && ramp.status.profile_target == 0.0f);
    const auto halfway = early.step(2800000, 3600);
    assert(fabsf(halfway.status.profile_target - 1.5f) < 0.01f);
    assert(fabsf(halfway.status.profile_fraction - 0.5f) < 0.001f);
    const auto extract = early.step(5300000, 4200);
    assert(extract.status.profile_stage == 3 && extract.status.profile_target == 2.0f);
    early.step(5500000, 8950);
    assert(early.owner.candidate.flow.pressure_limited &&
           early.owner.candidate.flow.effective_pressure_limit_mbar == 9000);

    Shot volume(program);
    bool matched = false;
    for (unsigned step = 0; step <= 200; ++step) {
        const auto reading = volume.step(step * 100000ULL, 2400);
        if (reading.status.profile_stage == 1) {
            assert(program.stages[0].exits[reading.profile_trace.rule].axis ==
                       COFFEE_PROFILE_STAGE_WATER);
            assert(reading.profile_trace.water_ml >= 65.0f);
            matched = true;
            break;
        }
    }
    assert(matched);

    Shot interrupted_samples(program);
    interrupted_samples.step(0, 2400);
    interrupted_samples.step(100000, 2400);
    auto sample = interrupted_samples.step(200000, 2400);
    const float before_gap = sample.status.profile_water_ml;
    assert(before_gap > 0.0f);
    sample = interrupted_samples.step(900000, 2400);
    assert(sample.status.profile_water_ml == before_gap);
    sample = interrupted_samples.step(1000000, 2400);
    assert(sample.status.profile_water_ml > before_gap);
}

static void check_pressure() {
    coffee_profile_program_t program = {};
    program.version = COFFEE_RECIPE_PROFILE_VERSION;
    program.stage_count = 2;
    auto &hold = program.stages[0];
    hold.pump = COFFEE_PROFILE_PUMP_PRESSURE;
    hold.end = 6.0f;
    hold.exit_count = 1;
    hold.exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0, COFFEE_PROFILE_ADVANCE, 0, 1.0f};
    auto &decline = program.stages[1];
    decline.pump = COFFEE_PROFILE_PUMP_PRESSURE;
    decline.curve = COFFEE_PROFILE_CURVE_LINEAR;
    decline.axis = COFFEE_PROFILE_STAGE_TIME;
    decline.start_source = COFFEE_PROFILE_START_PREVIOUS_COMMAND;
    decline.end = 4.0f;
    decline.span = 2.0f;
    decline.limit_enabled = 1;
    decline.limit = 1.8f;
    assert(coffee_profile_program_valid(&program));

    Shot shot(program);
    shot.step(0, 2100);
    const uint8_t starting_drive = shot.owner.candidate.desired_percent;
    shot.step(200000, 2300);
    const uint8_t correcting_drive = shot.owner.candidate.desired_percent;
    assert(correcting_drive > starting_drive);
    shot.step(400000, 8050);
    assert(shot.owner.candidate.desired_percent < correcting_drive);
    const auto next = shot.step(1000000, 4200);
    assert(next.status.profile_stage == 1 && next.status.profile_target == 6.0f);
    auto declining = shot.step(2000000, 4200);
    assert(declining.status.profile_target == 5.0f);
    const auto &settings = shot.owner.candidate.flow.settings;
    const float flow = coffee_pump_flow_model_predict(&shot.owner.flow_model,
        shot.owner.candidate.desired_percent, 4200, settings.drive_exponent,
        settings.pressure_coefficient_per_bar);
    assert(flow <= 1.9f);
    assert(shot.step(4000000, 4200).status.profile_target == 4.0f);

    program.stages[0].pump = COFFEE_PROFILE_PUMP_DRIVE;
    program.stages[0].end = 25.0f;
    decline.start_source = COFFEE_PROFILE_START_ACTUAL;
    decline.limit_enabled = 0;
    assert(coffee_profile_program_valid(&program));
    Shot from_drive(program);
    from_drive.step(0, 4200);
    assert(from_drive.owner.candidate.desired_percent == 25U);
    assert(from_drive.step(1000000, 4200).status.profile_stage == 1);
    assert(from_drive.owner.candidate.desired_percent == 42U);
}

static void check_pressure_fill_and_recovery(const coffee_profile_program_t &ramps) {
    coffee_profile_program_t program = {};
    program.version = COFFEE_RECIPE_PROFILE_VERSION;
    program.stage_count = 3;
    auto &fill = program.stages[0];
    fill.pump = COFFEE_PROFILE_PUMP_PRESSURE;
    fill.end = 1.5f;
    fill.exit_count = 1;
    fill.exits[0] = {COFFEE_PROFILE_SHOT_TIME, 0, COFFEE_PROFILE_ADVANCE, 0, 15};
    program.stages[1] = ramps.stages[0];
    program.stages[2] = ramps.stages[2];
    assert(coffee_profile_program_valid(&program));

    // The 13:34 shot kept raising drive while the circuit filled. Exercise
    // two dead zones so neither the fill nor recovery can assume 40%.
    for (unsigned points = 3; points <= 4; ++points) {
        Shot shot(program);
        auto &model = shot.owner.flow_model;
        auto &pump = shot.owner.candidate;
        for (unsigned i = 0; i < points; ++i) model.flow_cg_s[i] = 0;
        model.pressure_mbar[0] = 200;
        const unsigned floor = 10 * points;
        for (unsigned tick = 0; tick <= 15; ++tick) {
            shot.step(tick * 200000ULL, tick * 10);
            assert(pump.desired_percent == floor + 10);
        }
        shot.step(3200000, 1200);
        assert(pump.desired_percent < floor + 10); // brake before crossing 1.5 bar
        for (unsigned tick = 17; tick < 75; ++tick) shot.step(tick * 200000ULL, 3400);
        assert(pump.desired_percent == floor);
        assert(shot.step(15000000, 3400).status.profile_stage == 1);
        assert(pump.desired_percent == floor);
        shot.step(15200000, 3370);
        assert(pump.desired_percent > floor && pump.desired_percent <= floor + 3);
        const auto drive = pump.desired_percent;
        shot.step(15250000, 3370, true, true);
        assert(pump.desired_percent == drive);
        assert(shot.step(25000000, 4000).status.profile_stage == 2);
        assert(pump.desired_percent == 0);
    }
}

static void check_timed_pressure_ramps(const coffee_profile_program_t &program) {
    check_pressure_fill_and_recovery(program);
    // Both runs consume the same observations. Enabling capture must not
    // change the drive, advance an exit early or carry slope into the next stage.
    Shot shadow(program), control(program);
    shadow.owner.flow_debug_slot_index = 0;
    for (unsigned tick = 0; tick <= 100; ++tick) {
        const uint64_t elapsed = tick * 200000ULL;
        const int pressure = tick < 50 ? 3000 + 100 * tick : 8000 - 80 * (tick - 50);
        const auto plain = control.step(elapsed, pressure);
        const auto recorded = shadow.step(elapsed, pressure);
        const auto &row = recorded.debug;
        assert(!plain.debug_valid && recorded.debug_valid);
        assert(plain.status.profile_stage == recorded.status.profile_stage);
        assert(control.owner.candidate.desired_percent == shadow.owner.candidate.desired_percent);
        assert(row.stage == tick / 50 && row.flags & COFFEE_PUMP_FLOW_DEBUG_STAGED);
        if (tick % 50 == 0) {
            assert(isnan(row.forecast_bar));
            continue;
        }
        assert(row.flags & COFFEE_PUMP_FLOW_DEBUG_PRESSURE_RAMP);
        const float expected = tick < 50 ? fminf(9, 3 + 0.6f * (tick * 0.2f + 0.5f)) :
            fmaxf(3, 8 - 0.5f * ((tick - 50) * 0.2f + 0.5f));
        assert(fabsf(row.preview_bar - expected) < 0.001f);
        assert(isfinite(row.forecast_bar) && row.shadow_drive_percent >= 0 &&
               row.shadow_drive_percent <= 100);
    }

    Shot lag(program);
    lag.owner.flow_debug_slot_index = 0;
    lag.step(0, 3000);
    lag.owner.candidate.acknowledged_percent = 70;
    const auto rising = lag.step(200000, 3100);
    assert(rising.debug.forecast_bar > rising.debug.preview_bar);
    assert(rising.debug.shadow_drive_percent < rising.debug.acknowledged_percent);
    // The measured pressure still trails the curve. Higher acknowledged
    // inflow should already brake the rise, even with capture disabled.
    Shot slow(program), fast(program);
    slow.step(0, 3000);
    fast.step(0, 3000);
    fast.owner.candidate.acknowledged_percent = 70;
    slow.step(200000, 3100);
    fast.step(200000, 3100);
    assert(fast.owner.candidate.desired_percent < slow.owner.candidate.desired_percent);
    assert(fast.owner.candidate.desired_percent == lag.owner.candidate.desired_percent);
    assert(!lag.step(250000, 3100, true, true).debug_valid);
    assert(isnan(lag.step(900000, 4200).debug.forecast_bar));

    Shot shot(program);
    auto reading = shot.step(0, 3000);
    assert(reading.status.profile_stage == 0 && reading.status.profile_target == 3.0f);
    const uint8_t initial_rise_drive = shot.owner.candidate.desired_percent;
    assert(initial_rise_drive == 30U);
    reading = shot.step(2200000, 3800);
    assert(fabsf(reading.status.profile_target - 4.32f) < 0.001f);
    assert(shot.owner.candidate.desired_percent > initial_rise_drive);
    assert(shot.step(5000000, 5200).status.profile_target == 6.0f);
    reading = shot.step(9999000, 8000);
    assert(reading.status.profile_stage == 0 && reading.status.profile_exit == 0 &&
           fabsf(reading.status.profile_target - 8.9994f) < 0.0002f);
    const uint8_t drive_before_handoff = shot.owner.candidate.desired_percent;

    reading = shot.step(10000000, 8000);
    assert(reading.status.profile_stage == 1 && reading.status.profile_exit == COFFEE_PROFILE_ADVANCE &&
           reading.status.profile_exit_stage == 0 && reading.status.profile_target == 8.0f);
    const uint8_t initial_decline_drive = shot.owner.candidate.desired_percent;
    assert(initial_decline_drive == drive_before_handoff);
    reading = shot.step(12200000, 7800);
    assert(fabsf(reading.status.profile_fraction - 0.22f) < 0.001f);
    assert(fabsf(reading.status.profile_target - 6.9f) < 0.001f);
    assert(shot.owner.candidate.desired_percent < initial_decline_drive);
    assert(shot.step(15000000, 6200).status.profile_target == 5.5f);
    reading = shot.step(19999000, 4000);
    assert(reading.status.profile_stage == 1 && reading.status.profile_exit == 0 &&
           fabsf(reading.status.profile_target - 3.0005f) < 0.0002f);

    reading = shot.step(20000000, 4000);
    assert(reading.status.profile_stage == 2 && reading.status.profile_exit == COFFEE_PROFILE_ADVANCE &&
           reading.status.profile_exit_stage == 1 && reading.status.profile_pump == COFFEE_PROFILE_PUMP_OFF);

    Shot delayed_pressure(program);
    delayed_pressure.step(0, 3000);
    delayed_pressure.step(2200000, 3800);
    const uint8_t drive_before_gap = delayed_pressure.owner.candidate.desired_percent;
    assert(delayed_pressure.step(10000000, 8000, false).status.profile_stage == 1);
    assert(delayed_pressure.owner.candidate.desired_percent == drive_before_gap);
    const auto fresh = delayed_pressure.step(10100000, 8000);
    assert(isfinite(fresh.status.profile_target));
    assert(delayed_pressure.owner.candidate.desired_percent == drive_before_gap);
}

static void set_time_stage(coffee_profile_stage_t &stage, float output_g,
        float duration_s) {
    stage.pump = COFFEE_PROFILE_PUMP_TIME;
    stage.axis = COFFEE_PROFILE_STAGE_TIME;
    stage.end = output_g;
    stage.span = duration_s;
}

static void check_time(const coffee_profile_program_t &compiled) {
    assert(compiled.stage_count == 1 &&
           compiled.stages[0].pump == COFFEE_PROFILE_PUMP_TIME &&
           compiled.stages[0].end == 12.0f && compiled.stages[0].span == 4.0f);
    assert(coffee_profile_program_valid(&compiled));

    Shot starts_at_shot(compiled);
    starts_at_shot.cup_output(1.5f, 500000);
    auto reading = starts_at_shot.step(500000, 2100);
    assert(fabsf(reading.status.profile_target - 3.0f) < 0.01f);
    assert(reading.status.profile_pump == COFFEE_PROFILE_PUMP_TIME &&
           reading.profile_trace.pump == COFFEE_PROFILE_PUMP_TIME);

    Shot on_time(compiled);
    on_time.cup_output(0.0f, 0);
    on_time.step(0, 2100);
    on_time.cup_output(6.0f, 2000000);
    reading = on_time.step(2000000, 2100);
    assert(fabsf(reading.status.profile_target - 3.0f) < 0.01f);

    Shot behind(compiled);
    behind.cup_output(0.0f, 0);
    behind.step(0, 2100);
    behind.cup_output(3.0f, 2000000);
    reading = behind.step(2000000, 2100);
    assert(fabsf(reading.status.profile_target - 4.5f) < 0.01f);

    Shot ahead(compiled);
    ahead.cup_output(0.0f, 0);
    ahead.step(0, 2100);
    ahead.cup_output(9.0f, 2000000);
    reading = ahead.step(2000000, 2100);
    assert(fabsf(reading.status.profile_target - 1.5f) < 0.01f);
    assert(behind.owner.candidate.desired_percent > ahead.owner.candidate.desired_percent);

    Shot no_scale(compiled);
    no_scale.step(5000000, 2100);
    reading = no_scale.step(8000000, 2100);
    assert(isfinite(reading.status.profile_target) &&
           fabsf(reading.status.profile_target - 3.0f) < 0.01f);

    Shot late(compiled);
    late.cup_output(0.0f, 0);
    late.step(0, 2100);
    late.cup_output(3.0f, 5000000);
    reading = late.step(5000000, 2100);
    const auto &settings = late.owner.candidate.flow.settings;
    const float achievable = coffee_pump_flow_model_predict(&late.owner.flow_model,
        100.0f, 2100.0f, settings.drive_exponent,
        settings.pressure_coefficient_per_bar);
    assert(fabsf(reading.status.profile_target - achievable) < 0.01f);

    late.cup_output(12.0f, 5010000);
    reading = late.step(5010000, 2100);
    assert(reading.status.profile_target == 0.0f && !reading.status.profile_pump_on &&
           reading.status.profile_exit == 0);
    late.input.pump_measurements.scale_valid = 0;
    reading = late.step(5020000, 2100);
    assert(reading.status.profile_target == 0.0f &&
           late.owner.candidate.desired_percent == 0);

    Shot blind_pressure(compiled);
    blind_pressure.cup_output(0.0f, 0);
    blind_pressure.step(0, 2000);
    blind_pressure.cup_output(12.0f, 9000000);
    reading = blind_pressure.step(9000000, 2000, false);
    assert(reading.status.profile_target == 0.0f &&
           blind_pressure.owner.candidate.desired_percent == 0);

    coffee_profile_program_t reset = {};
    reset.version = COFFEE_RECIPE_PROFILE_VERSION;
    reset.stage_count = 2;
    set_time_stage(reset.stages[0], 6.0f, 2.0f);
    reset.stages[0].exit_count = 1;
    reset.stages[0].exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0,
        COFFEE_PROFILE_ADVANCE, 0, 2.0f};
    set_time_stage(reset.stages[1], 8.0f, 4.0f);
    assert(coffee_profile_program_valid(&reset));
    Shot next_stage(reset);
    next_stage.cup_output(0.0f, 0);
    next_stage.step(0, 2100);
    next_stage.cup_output(6.0f, 1500000);
    assert(next_stage.step(1500000, 2100).status.profile_target == 0.0f);
    next_stage.cup_output(6.0f, 2000000);
    reading = next_stage.step(2000000, 2100);
    assert(reading.status.profile_stage == 1 &&
           next_stage.owner.profile_candidate.stage_start_us == 3000000ULL &&
           fabsf(reading.status.profile_target - 0.5f) < 0.01f);
    next_stage.cup_output(9.0f, 3000000);
    reading = next_stage.step(3000000, 2100);
    assert(reading.status.profile_target == 0.0f && !reading.status.profile_pump_on);

    coffee_profile_program_t recover_scale = {};
    recover_scale.version = COFFEE_RECIPE_PROFILE_VERSION;
    recover_scale.stage_count = 2;
    recover_scale.stages[0].pump = COFFEE_PROFILE_PUMP_DRIVE;
    recover_scale.stages[0].end = 30.0f;
    recover_scale.stages[0].exit_count = 1;
    recover_scale.stages[0].exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0,
        COFFEE_PROFILE_ADVANCE, 0, 2.0f};
    set_time_stage(recover_scale.stages[1], 12.0f, 10.0f);
    assert(coffee_profile_program_valid(&recover_scale));
    Shot scale_returns(recover_scale);
    scale_returns.step(0, 2000);
    reading = scale_returns.step(2000000, 2000);
    assert(reading.status.profile_stage == 1 &&
           fabsf(reading.status.profile_target - 1.2f) < 0.01f);
    assert(reading.status.profile_goal_g == 12.0f);
    scale_returns.cup_output(3.0f, 3000000);
    reading = scale_returns.step(3000000, 2000);
    assert(fabsf(reading.status.profile_target - 1.0f) < 0.01f);
    scale_returns.cup_output(11.0f, 4000000);
    reading = scale_returns.step(4000000, 2000);
    assert(fabsf(reading.status.profile_target - 0.125f) < 0.01f);

    coffee_profile_program_t stage_limited = {};
    stage_limited.version = COFFEE_RECIPE_PROFILE_VERSION;
    stage_limited.stage_count = 1;
    set_time_stage(stage_limited.stages[0], 12.0f, 4.0f);
    stage_limited.stages[0].limit_enabled = 1;
    stage_limited.stages[0].limit = 4.0f;
    assert(coffee_profile_program_valid(&stage_limited));
    Shot stage_guard(stage_limited);
    stage_guard.cup_output(0.0f, 0);
    stage_guard.step(0, 2100);
    stage_guard.cup_output(3.0f, 5000000);
    reading = stage_guard.step(5000000, 3900);
    const uint8_t stage_limited_drive = stage_guard.owner.candidate.desired_percent;
    assert(reading.status.profile_target > 0.0f &&
           stage_guard.owner.candidate.flow.pressure_limited &&
           stage_guard.owner.candidate.flow.effective_pressure_limit_mbar == 4000 &&
           stage_limited_drive < 100);
    stage_guard.cup_output(3.0f, 5010000);
    reading = stage_guard.step(5010000, 3900, true, true);
    assert(stage_guard.owner.candidate.flow.pressure_limited &&
           stage_guard.owner.candidate.desired_percent <= stage_limited_drive);
    stage_guard.cup_output(3.0f, 5020000);
    reading = stage_guard.step(5020000, 3000);
    assert(!stage_guard.owner.candidate.flow.pressure_limited &&
           stage_guard.owner.candidate.flow.pressure_release_seen &&
           stage_guard.owner.candidate.desired_percent > stage_limited_drive &&
           stage_guard.owner.candidate.desired_percent <=
               stage_guard.owner.candidate.flow.shot_drive_ceiling_percent);

    Shot global_guard(compiled);
    global_guard.cup_output(0.0f, 0);
    global_guard.step(0, 2100);
    const int32_t global_limit = coffee_pump_flow_model_effective_pressure_limit_mbar(
        &global_guard.owner.flow_model,
        global_guard.owner.candidate.flow_settings.max_pressure_mbar);
    assert(global_limit > 500);
    global_guard.cup_output(3.0f, 5000000);
    reading = global_guard.step(5000000, global_limit - 100);
    const uint8_t global_limited_drive = global_guard.owner.candidate.desired_percent;
    assert(reading.status.profile_target > 0.0f &&
           global_guard.owner.candidate.flow.pressure_limited &&
           global_guard.owner.candidate.flow.effective_pressure_limit_mbar == global_limit &&
           global_limited_drive < 100);
    global_guard.cup_output(3.0f, 5010000);
    global_guard.step(5010000, global_limit - 100, true, true);
    assert(global_guard.owner.candidate.flow.pressure_limited &&
           global_guard.owner.candidate.desired_percent <= global_limited_drive);
    global_guard.cup_output(3.0f, 5020000);
    global_guard.step(5020000, global_limit - 500);
    assert(!global_guard.owner.candidate.flow.pressure_limited &&
           global_guard.owner.candidate.flow.pressure_release_seen &&
           global_guard.owner.candidate.desired_percent > global_limited_drive &&
           global_guard.owner.candidate.desired_percent <=
               global_guard.owner.candidate.flow.shot_drive_ceiling_percent);

    Shot manual(compiled);
    manual.cup_output(0.0f, 0);
    manual.step(0, 2100);
    assert(coffee_pump_strength_override(&manual.owner.candidate, 42,
        "one-shot", 0));
    reading = manual.step(1000000, 2100);
    assert(reading.status.profile_target > 0.0f &&
           manual.owner.candidate.desired_percent == 42);
    const int32_t manual_limit = coffee_pump_flow_model_effective_pressure_limit_mbar(
        &manual.owner.flow_model, manual.owner.candidate.flow_settings.max_pressure_mbar);
    manual.cup_output(0.0f, 5000000);
    manual.step(5000000, manual_limit - 100);
    assert(manual.owner.candidate.active_override &&
           manual.owner.candidate.flow.pressure_limited &&
           manual.owner.candidate.desired_percent < 42);
}

static void check_off_first_without_recorder() {
    coffee_profile_program_t program = {};
    program.version = COFFEE_RECIPE_PROFILE_VERSION;
    program.stage_count = 2;
    program.stages[0].pump = COFFEE_PROFILE_PUMP_OFF;
    program.stages[0].exit_count = 1;
    program.stages[0].exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0, COFFEE_PROFILE_ADVANCE, 0, 1.0f};
    program.stages[1].pump = COFFEE_PROFILE_PUMP_DRIVE;
    program.stages[1].end = 42.0f;
    assert(coffee_profile_program_valid(&program));
    Shot shot(program);
    auto &request = shot.input.native_request;
    request.valid = 1;
    request.execution_start_us = shot.input.shot_live.start_monotonic_us;
    strcpy(request.shot_id, "pinned-shot");
    strcpy(shot.input.pump_recipe.shot_id, request.shot_id);
    shot.input.shot_live.phase = COFFEE_SHOT_LIVE_IDLE;
    shot.input.pump_measurements.machine_stop_observed = 1;
    const auto off = shot.step(0, 100);
    assert(off.shot_started && !off.status.profile_pump_on && shot.owner.candidate.desired_percent == 0);
    const auto drive = shot.step(1000000, 200);
    assert(drive.status.profile_stage == 1 && drive.status.profile_pump_on &&
           shot.owner.candidate.desired_percent == 42);
}

static void check_time_count_scope(const coffee_profile_program_t &program) {
    assert(program.stage_count == 4 && program.count_time_from[3] == 0x0005U);
    assert(coffee_profile_program_valid(&program));
    coffee_profile_program_t pump_off_scope = program;
    pump_off_scope.count_time_from[3] = 0x0007U;
    assert(coffee_profile_program_valid(&pump_off_scope));
    coffee_profile_program_t malformed = program;
    malformed.count_time_from[0] = 1U;
    assert(!coffee_profile_program_valid(&malformed));
    malformed = program;
    malformed.count_time_from[2] = 1U;
    assert(!coffee_profile_program_valid(&malformed));
    malformed = program;
    malformed.count_time_from[3] = 0x000dU;
    assert(!coffee_profile_program_valid(&malformed));
    malformed = program;
    malformed.count_time_from[4] = 1U;
    assert(!coffee_profile_program_valid(&malformed));
    Shot shot(program);
    shot.cup_output(0.0f, 0);
    auto reading = shot.step(0, 2100);
    assert(reading.status.profile_stage == 0);
    reading = shot.step(2000000, 2100);
    assert(reading.status.profile_stage == 1);
    reading = shot.step(7000000, 2100);
    assert(reading.status.profile_stage == 2);
    shot.cup_output(4.0f, 9000000);
    assert(shot.step(9000000, 2100).status.profile_stage == 2);
    shot.cup_output(4.0f, 10000000);
    reading = shot.step(10000000, 2100);
    assert(reading.status.profile_stage == 3 &&
           shot.owner.profile_candidate.stage_start_us == 11000000ULL &&
           shot.owner.profile_candidate.stage_actual_duration_us[0] == 2000000ULL &&
           shot.owner.profile_candidate.stage_actual_duration_us[1] == 5000000ULL &&
           shot.owner.profile_candidate.stage_actual_duration_us[2] == 3000000ULL &&
           shot.owner.profile_candidate.count_time_from_seconds == 5.0f);
    shot.cup_output(4.0f, 11000000);
    reading = shot.step(11000000, 2100);
    assert(reading.status.profile_stage == 3 &&
           fabsf(reading.status.profile_target - 8.0f / 6.0f) < 0.01f);
}

static void check_gagne(const coffee_profile_program_t &program) {
    Shot shot(program);
    assert(shot.step(0, 1000).status.profile_target == 5.0f);
    assert(shot.step(4000000, 1500).status.profile_target == 2.0f);
    assert(shot.step(8000000, 4000).status.profile_target == 9.0f);
    assert(shot.step(11000000, 8000).status.profile_stage == 3);
    const auto &settings = shot.owner.candidate.flow.settings;
    shot.owner.candidate.acknowledged_percent = 52;
    const float captured = coffee_pump_flow_model_predict(&shot.owner.flow_model,
        52, 7800, settings.drive_exponent, settings.pressure_coefficient_per_bar);
    auto hold = shot.step(17000000, 7800);
    assert(hold.status.profile_stage == 4 &&
           fabsf(hold.status.profile_target - captured) < 0.0001f);
    shot.owner.candidate.acknowledged_percent = 42;
    hold = shot.step(17100000, 7000);
    assert(fabsf(hold.status.profile_target - captured) < 0.0001f);
    shot.input.shot_live.scale_eligible = 1;
    shot.input.shot_live.has_last_weight_delta = 1;
    shot.input.shot_live.last_weight_delta_cg = 3600;
    shot.input.pump_measurements.scale_valid = 1;
    shot.input.pump_measurements.scale_received_us = 18200000;
    hold = shot.step(17200000, 7000);
    assert(hold.status.profile_exit == COFFEE_PROFILE_FINISH);
    assert(program.stages[4].exits[hold.profile_trace.rule].axis == COFFEE_PROFILE_CUP_WEIGHT);
}

static void check_gentle(const coffee_profile_program_t &program) {
    assert(coffee_profile_yield_target(&program) == 36.0f);
    assert(program.finish[1].axis == COFFEE_PROFILE_WATER_FROM_STAGE &&
           program.finish[1].from_stage == 3 && program.finish[1].value == 36.0f);
    Shot shot(program);
    BrewPumpDecisionResult decision = {};
    for (uint64_t at = 0; at <= 23000000ULL; at += 100000ULL) {
        decision = shot.step(at, 2100);
        assert(decision.status.profile_exit != COFFEE_PROFILE_FINISH);
    }
    assert(decision.status.profile_stage == 3 && decision.status.profile_water_ml > 36.0f);
    assert(decision.status.profile_temperature_c == 88.0f);
    const float prefill_water = decision.status.profile_water_ml;
    bool completed = false;
    for (uint64_t at = 23100000; at <= 60000000; at += 100000ULL) {
        decision = shot.step(at, 4800);
        if (decision.status.profile_exit != COFFEE_PROFILE_FINISH) continue;
        assert(decision.status.profile_global_exit && decision.status.profile_exit_rule == 1);
        assert(decision.status.profile_water_ml - prefill_water >= 36.0f);
        completed = true;
        break;
    }
    assert(completed);
}

static void check_pressurized_bloom() {
    const coffee_profile_program_t no_profile = {};
    Shot shot(no_profile);
    for (unsigned i = 0; i < 3; ++i) shot.owner.flow_model.flow_cg_s[i] = 0;
    auto &recipe = shot.input.pump_recipe;
    recipe.profile_kind = COFFEE_RECIPE_VICTORIA;
    recipe.pump_strength_percent = 75;
    recipe.preinfusion_enabled = 1;
    recipe.preinfusion_start_percent = 60;
    recipe.preinfusion_target_pressure_mbar = 3500;
    recipe.bloom_duration_s = 5.0f;
    recipe.pressurized_bloom_duration_s = 5.0f;

    auto decision = shot.step(0, 2000);
    assert(decision.shot_started &&
           shot.owner.candidate.preinfusion.phase ==
               COFFEE_PREINFUSION_ACQUIRING_PRESSURE &&
           shot.owner.candidate.desired_percent == 60);
    decision = shot.step(1000000, 3500);
    const uint8_t at_target = shot.owner.candidate.desired_percent;
    assert(shot.owner.candidate.preinfusion.phase ==
               COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
           shot.owner.candidate.preinfusion.bloom_start_us == 0 &&
           shot.owner.candidate.preinfusion.pressurized_bloom_deadline_us ==
               7000000 && at_target == 30);

    shot.step(1500000, 3000);
    const uint8_t after_dip = shot.owner.candidate.desired_percent;
    assert(after_dip == 33);
    shot.step(2000000, 4200);
    assert(shot.owner.candidate.desired_percent == at_target);

    decision = shot.step(6100000, 3500);
    assert(shot.owner.candidate.preinfusion.phase == COFFEE_PREINFUSION_BLOOM &&
           shot.owner.candidate.desired_percent == 0 &&
           shot.owner.candidate.preinfusion.bloom_start_us == 7100000 &&
           shot.owner.candidate.preinfusion.bloom_end_us == 0 &&
           !decision.status.profile_active);
    decision = shot.step(11100000, 3500);
    assert(shot.owner.candidate.preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
           shot.owner.candidate.desired_percent == 75 &&
           shot.owner.candidate.preinfusion.bloom_end_us == 12100000 &&
           shot.owner.candidate.preinfusion.normal_brew_start_us == 12100000);

    Shot reversal(no_profile);
    auto &reversal_recipe = reversal.input.pump_recipe;
    reversal_recipe.profile_kind = COFFEE_RECIPE_VICTORIA;
    reversal_recipe.pump_strength_percent = 75;
    reversal_recipe.preinfusion_enabled = 1;
    reversal_recipe.preinfusion_start_percent = 26;
    reversal_recipe.preinfusion_target_pressure_mbar = 3500;
    reversal_recipe.bloom_duration_s = 5.0f;
    reversal_recipe.pressurized_bloom_duration_s = 30.0f;
    reversal.step(0, 2000);
    reversal.step(1000000, 3500);
    assert(reversal.owner.candidate.desired_percent == 0);
    for (uint64_t at = 2000000; at <= 5000000; at += 1000000)
        reversal.step(at, 0);
    assert(reversal.owner.candidate.preinfusion.phase ==
               COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
           reversal.owner.candidate.desired_percent == 100);
    reversal.step(6000000, 6000);
    assert(reversal.owner.candidate.desired_percent < 100 &&
           reversal.owner.candidate.desired_percent > 0);

    Shot legacy(no_profile);
    auto &legacy_recipe = legacy.input.pump_recipe;
    legacy_recipe.profile_kind = COFFEE_RECIPE_VICTORIA;
    legacy_recipe.pump_strength_percent = 75;
    legacy_recipe.preinfusion_enabled = 1;
    legacy_recipe.preinfusion_start_percent = 26;
    legacy_recipe.preinfusion_target_pressure_mbar = 3500;
    legacy_recipe.bloom_duration_s = 5.0f;
    // Old snapshots have no value for this field, so its zero default keeps
    // target acquisition followed directly by pump-off bloom.
    legacy.step(0, 2000);
    legacy.step(1000000, 3500);
    assert(legacy.owner.candidate.preinfusion.phase == COFFEE_PREINFUSION_BLOOM &&
           legacy.owner.candidate.desired_percent == 0 &&
           legacy.owner.candidate.preinfusion.bloom_start_us == 2000000);
    legacy.step(6000000, 3500);
    assert(legacy.owner.candidate.preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
           legacy.owner.candidate.desired_percent == 75);
}

static void check_script_pilot(const coffee_profile_program_t &program) {
    assert(program.stage_count == 3);
    assert(program.stages[0].pump == COFFEE_PROFILE_PUMP_PRESSURE &&
           program.stages[0].end == 3.0f &&
           program.stages[0].exit_count == 1 &&
           program.stages[0].exits[0].axis == COFFEE_PROFILE_PRESSURE &&
           program.stages[0].exits[0].action == COFFEE_PROFILE_ADVANCE);
    assert(program.stages[1].pump == COFFEE_PROFILE_PUMP_OFF &&
           program.stages[1].exit_count == 1 &&
           program.stages[1].exits[0].axis == COFFEE_PROFILE_STAGE_TIME &&
           program.stages[1].exits[0].action == COFFEE_PROFILE_ADVANCE &&
           program.stages[1].exits[0].value == 4.0f);
    assert(program.stages[2].pump == COFFEE_PROFILE_PUMP_DRIVE &&
           program.stages[2].end == 55.0f);

    Shot shot(program);
    auto reading = shot.step(0, 2000);
    assert(reading.status.profile_stage == 0 &&
           reading.status.profile_pump == COFFEE_PROFILE_PUMP_PRESSURE &&
           reading.status.profile_target == 3.0f);
    reading = shot.step(500000, 2900);
    assert(reading.status.profile_stage == 0);
    reading = shot.step(1000000, 3000);
    assert(reading.status.profile_stage == 1 &&
           reading.status.profile_pump == COFFEE_PROFILE_PUMP_OFF &&
           reading.status.profile_target == 0.0f &&
           shot.owner.candidate.desired_percent == 0);
    reading = shot.step(4999999, 500);
    assert(reading.status.profile_stage == 1);
    reading = shot.step(5000000, 500);
    assert(reading.status.profile_stage == 2 &&
           reading.status.profile_pump == COFFEE_PROFILE_PUMP_DRIVE &&
           reading.status.profile_target == 55.0f);

    Shot stopped_bloom(program);
    stopped_bloom.step(0, 2000);
    stopped_bloom.step(1000000, 3000);
    reading = stopped_bloom.step(4999999, 500);
    assert(reading.status.profile_stage == 1);
    stopped_bloom.input.input.brew_button = 1;
    stopped_bloom.input.input.brew_rise_rx_us =
        stopped_bloom.input.shot_live.start_monotonic_us + 5000000ULL;
    stopped_bloom.step(5000000, 500);
    assert(stopped_bloom.owner.profile_candidate.stage == 1 &&
           stopped_bloom.owner.candidate.desired_percent == 0);

    stopped_bloom.input.shot_live.phase = COFFEE_SHOT_LIVE_TAIL;
    stopped_bloom.input.pump_measurements.machine_stop_observed = 1;
    const auto stopped = stopped_bloom.step(5100000, 500);
    assert(stopped.shot_ended && !stopped_bloom.owner.candidate.shot_active);
}

static coffee_profile_program_t read_program(const char *path) {
    FILE *input = fopen(path, "rb");
    assert(input);
    coffee_profile_program_t profile = {};
    assert(fread(&profile, sizeof(profile), 1, input) == 1);
    fclose(input);
    assert(coffee_profile_program_valid(&profile));
    return profile;
}

int main(int argc, const char **argv) {
    if (argc == 3 && strcmp(argv[1], "--script-pilot") == 0) {
        check_script_pilot(read_program(argv[2]));
        return 0;
    }
    assert(argc == 7);
    check_blooming(read_program(argv[1]));
    check_gagne(read_program(argv[2]));
    check_gentle(read_program(argv[3]));
    check_time(read_program(argv[4]));
    check_time_count_scope(read_program(argv[5]));
    check_timed_pressure_ramps(read_program(argv[6]));
    check_pressure();
    check_staged_backoff();
    check_staged_learning(false);
    check_staged_learning(true);
    check_pressurized_bloom();
    check_off_first_without_recorder();
}
