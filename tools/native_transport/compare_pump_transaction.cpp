// Compare the actual pump decision transaction across the upstream and Rust
// builds. Emit named values only, so no C padding or object addresses enter
// the comparison. A delayed ACK and selection may race a calculation.
#include "brew_pump_decision.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef REFERENCE
static coffee_pump_strength_state_t s_pump_strength;
static coffee_pump_flow_learning_state_t s_pump_flow_learning_state;
static coffee_pump_flow_model_t s_pump_flow_model;
static uint32_t s_pump_flow_model_revision, s_brew_pump_command_generation;
#else
static PumpOwner s_pump;
static auto &s_pump_strength = s_pump.state;
static auto &s_pump_flow_model = s_pump.model;
static auto &s_pump_flow_learning_state = s_pump.prior;
static auto &s_pump_flow_model_revision = s_pump.model_revision;
static auto &s_brew_pump_command_generation = s_pump.generation;
#endif
#ifdef REFERENCE
static struct { bool pending; } s_pump_auto_stop_handoff;
#else
static auto &s_pump_auto_stop_handoff = s_pump.stop;
#endif
static bool woken;
static void pump_strength_notify_worker() { woken = true; }
#define portENTER_CRITICAL(lock) ((void)0)
#define portEXIT_CRITICAL(lock) ((void)0)
#include "pump_publication.inc"

static void emit(float value) {
    if (std::isnan(value)) std::printf(" nan");
    else std::printf(" %a", static_cast<double>(value));
}
template<typename T> static void emit(T v) {
    std::printf(" %lld", static_cast<long long>(v));
}
template<typename... T> static void trace(const T &...values) {
    (emit(values), ...);
}

static void configure(unsigned trial, const coffee_pump_strength_state_t &pump,
                      coffee_pump_flow_model_t model) {
    s_pump_strength = pump;
    s_pump_flow_model = {};
    s_pump_flow_model_revision = 0;
    s_brew_pump_command_generation = 1;
    s_pump_auto_stop_handoff.pending = trial % 23 == 1;
    woken = false;
    auto next = pump.flow_settings;
    coffee_pump_flow_learning_state_default(&next, &s_pump_flow_learning_state);
    auto &prior = s_pump_flow_learning_state;
    prior.covariance_nn = 2;
    prior.delay_log_evidence[3] = -3;
    prior.delay_observations = 10;
    if (trial & 1) next.drive_exponent += 0.1f;
    if (trial & 2) next.delay_ms += 25;
    if (trial & 4) next.enabled = 0;
    auto replacement = prior;
    if (trial & 8) prior.valid = 0;
    if (trial & 16) replacement.mean_drive_exponent = next.drive_exponent;
    if (trial % 11 == 3) model.pressure_mbar[7] = 12001;
    if (trial % 13 == 4) model.flow_cg_s[8] = 2001;
    const bool accepted = coffee_data_plane_pump_flow_configure_state(
        &next, (trial & 32) ? nullptr : &model, (trial & 64) ? &replacement : nullptr,
        pump.flow_revision + (trial % 17 == 5));
    trace(accepted, woken, s_brew_pump_command_generation, s_pump_flow_model_revision,
          s_pump_strength.desired_percent, s_pump_flow_model.flow_cg_s[8], prior.valid,
          prior.mean_drive_exponent, prior.covariance_nn, prior.delay_ms,
          prior.delay_observations, prior.delay_log_evidence[3]);
}

static void scenario(unsigned trial) {
    coffee_pump_strength_state_t pump = {};
    coffee_pump_strength_init(&pump);
    coffee_pump_strength_worker_available(&pump, true);
    assert(coffee_pump_strength_select_recipe(&pump, "coffee", 1, 68));
    coffee_pump_strength_startup_calibration_update(&pump,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 50, true, 0, nullptr);
    assert(coffee_pump_strength_record_set_ack(&pump, 100));
    assert(coffee_pump_strength_flow_configure(&pump, !(trial & 16), 1000, 0));
    if (trial & 2) {
        const auto token = pump.idle_generation;
        assert(coffee_pump_strength_override(&pump, 58, nullptr, token));
        assert(!coffee_pump_strength_reset(&pump, nullptr, token));
    }
    if (trial & 128) {
        assert(coffee_pump_strength_update_steam_mode(&pump, true));
        assert(!coffee_pump_strength_update_steam_mode(&pump, false));
        assert(coffee_pump_strength_record_set_ack(&pump, 100));
        assert(coffee_pump_strength_brew_flush_set(&pump, true));
        assert(coffee_pump_strength_brew_flush_set(&pump, false));
    }
    coffee_pump_flow_learning_state_t prior = {};
    coffee_pump_flow_learning_state_default(&pump.flow_settings, &prior);
    coffee_pump_flow_model_t model = {};
    model.flow_valid = model.pressure_valid = 1;
    for (unsigned i = 0; i < 10; ++i) {
        model.flow_cg_s[i] = i * 57;
        model.pressure_mbar[i] = i * 1200;
    }
    BrewPumpDecisionScratch owner = {};
    owner.flow_debug_slot_index = 0;
    coffee_brew_runtime_snapshot_t s = {};
    auto &recipe = s.pump_recipe;
    auto &live = s.shot_live;
    auto &m = s.pump_measurements;
    recipe.valid = 1;
    recipe.recipe_revision = 1;
    recipe.pump_strength_percent = 68;
    recipe.target_time_s = 26;
    recipe.target_output_g = 40;
    std::strcpy(recipe.recipe_id, "coffee");
    if (trial & 1) {
        recipe.profile_kind = COFFEE_RECIPE_STAGES;
        auto &program = owner.profile_program;
        program.version = COFFEE_RECIPE_PROFILE_VERSION;
        program.stage_count = 3;
        for (unsigned i = 0; i < 3; ++i) {
            auto &stage = program.stages[i];
            stage.pump = 1 + ((trial / 2 + i) % 4);
            stage.start = 1;
            stage.end = stage.pump == 1 ? 66 : stage.pump == 2 ? 2 : stage.pump == 3 ? 8 : 32;
            stage.curve = stage.pump == 4 ? 0 : (trial / 8 + i) % 4;
            stage.axis = COFFEE_PROFILE_STAGE_TIME;
            stage.span = stage.pump == 4 ? 24 : 1;
            stage.temperature_c = 93 + i;
            stage.exit_count = 1;
            stage.exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0,
                i == 2 ? COFFEE_PROFILE_FINISH : COFFEE_PROFILE_ADVANCE, 0,
                i == 2 ? 9.0f : 2.0f};
        }
    } else {
        recipe.preinfusion_enabled = (trial >> 2) & 1;
        recipe.preinfusion_start_percent = 27;
        recipe.preinfusion_target_pressure_mbar = 3000;
        recipe.bloom_duration_s = 0.6f;
        recipe.pressurized_bloom_duration_s = (trial & 8) ? 0.5f : 0;
    }

    for (unsigned step = 0; step < 160; ++step) {
        const uint64_t now = 1000000ULL + 100000ULL * step;
        s.input.now_us = now;
        const bool running = step < 152;
        s.input.timer_state = running ? COFFEE_MACHINE_TIMER_SHOT : 0;
        live.phase = running ? COFFEE_SHOT_LIVE_MACHINE : 0;
        std::strcpy(live.shot_id, "shot");
        live.start_monotonic_us = 1000000;
        live.scale_eligible = live.has_last_weight_delta = 1;
        live.last_weight_delta_cg = step * 11;
        live.has_cup_onset = step >= 12;
        live.cup_onset_us = live.has_cup_onset ? 2200000 : 0;
        live.shot_scale_epoch = live.cup_onset_epoch = 1;
        live.scale_flow_epoch = m.scale_flow_epoch = m.scale_generation =
            (step >= 75 && (trial & 32)) ? 2 : 1;
        m.scale_sequence = step / 2 + 1;
        m.pressure_sequence = step + 1;
        m.pressure_valid = m.pressure_fresh = !(step == 0 && (trial & 64));
        m.scale_valid = m.scale_flow_valid = !((trial & 8) && step % 27 == 26);
        m.captured_us = now;
        m.pressure_received_us = (trial & 16) && step == 61 ? now - 700000 : now;
        m.scale_received_us = now - (step % 2) * 100000;
        m.filtered_pressure_mbar = step < 12 ? step * 660 :
            (trial & 32) && step % 33 < 5 ? 10200 : 7200 + step * 61 % 700;
        m.reported_flow_cg_s = 110 + (step * 17 + trial * 3) % 100;
        m.auto_stop_pending = (trial & 32) && step >= 152;
        m.auto_stop_complete = step >= 155;
        m.auto_stop_owner_id = 55;
        bool accepted = false;
        if ((trial & 16) && step == 21)
            accepted = coffee_pump_strength_override(&pump, 52, "shot", 0);
        if (step == 47)
            accepted = coffee_pump_strength_reset(&pump, (trial & 4) ? "other" : "shot", 0, now);
        if ((trial & 128) && step == 91)
            accepted = coffee_pump_strength_flow_configure(&pump, false, 500, pump.flow_revision);
#ifdef REFERENCE
        owner.prepare(pump, 1, model, 2, prior);
#else
        owner.prepare(pump, model, 2, prior);
#endif
        coffee_brew_pump_decision_calculate(&owner, &s);
#ifdef REFERENCE
        owner.retain_completion();
#else
        owner.retain_completion(pump.shot_id);
#endif
        if ((trial & 8) && step == 29)
            coffee_pump_strength_failure(&pump, "set_no_ack");
        else if (!(trial & 8) || step < 29 || step > 34)
            assert(coffee_pump_strength_record_set_ack(&pump, pump.desired_percent));
        if (step == 151)
            assert(coffee_pump_strength_select_recipe(&pump, "next", 2, 75));
        const auto &result = owner.result;
        const bool notify = result.changes_pump() && owner.apply_to(pump);
        const auto &status = result.status;
        if (status.profile_active && result.changes_pump()) {
            owner.profile = owner.profile_candidate;
            owner.profile.pump_off = !status.profile_pump || pump.desired_percent == 0;
        }
        const auto &f = pump.flow;
        const auto &d = result.debug;
        trace(trial, step, accepted, notify, pump.shot_active, pump.idle_generation,
              pump.desired_generation, pump.desired_percent, pump.readiness,
              pump.acknowledged_percent, pump.set_ack_uncertain, pump.recovery_pending,
              pump.idle_apply_pending, pump.active_override, pump.flow_revision,
              pump.preinfusion.phase, pump.preinfusion.failure_reason, pump.preinfusion.generation,
              f.state, f.reason, f.pressure_limited, f.output_percent, f.flow_error_percent,
              f.predicted_flow_g_s, f.last_pressure_sequence, f.ramp_complete_us,
              result.shot_started, result.shot_ended, result.completed_revision,
              result.completed_manual_override, result.learning_promoted, result.cancel_auto_stop_owner_id,
              status.profile_stage, status.profile_pump_on, status.profile_target,
              status.profile_exit, status.profile_fraction, status.profile_water_ml,
              status.profile_inlet_ml_s, status.flow_ramp_complete_us,
              result.debug_valid, d.flags, d.desired_percent, d.predicted_flow_g_s,
              d.target_drive_percent, d.forecast_bar, d.preview_bar, d.shadow_drive_percent);
        coffee_pump_strength_status_t published;
#ifdef REFERENCE
        pump_strength_copy_status(pump, &published);
#else
        s_pump.state = pump;
        coffee_drive_status(&s_pump, &published);
#endif
        trace(published.flow_change_pending, published.flow_shot_settings.delay_ms,
              published.flow_effective_percent, published.flow_prediction_valid,
              published.flow_predicted_g_s, published.preinfusion_acquisition_deadline_us,
              published.normal_brew_start_us, published.bloom_end_us, published.readiness,
              published.flow_pressure_limited, published.flow_sample_received_us);
        if (step == 85 || step == 159) configure(trial, pump, model);
        std::printf(" %s|%s|%s\n", published.shot_id, published.error, result.completed_shot_id);
    }
}

int main() {
    for (unsigned trial = 0; trial < 256; ++trial) scenario(trial);
}
