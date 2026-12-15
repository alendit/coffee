// Compiled by tools.check_rust_parity against both the linked Rust library
// and the original header selected from Git.
#include "pump_flow_controller.hpp"
#include "preinfusion_controller.hpp"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#undef COFFEE_PUMP_FLOW_MODEL_HPP
#undef COFFEE_PUMP_FLOW_CONTROLLER_HPP
#undef COFFEE_PREINFUSION_CONTROLLER_HPP
namespace original {
#include "upstream_pump_flow_model.hpp"
}

static uint32_t seed = 921519;
static uint32_t word() {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void same(float a, float b) {
    assert((isnan(a) && isnan(b)) || !memcmp(&a, &b, sizeof a));
}

static void compare_learning() {
    coffee_pump_flow_model_t model = {};
    model.pressure_valid = model.flow_valid = 1;
    model.flow_cg_s[9] = 1000;
    coffee_pump_flow_learning_state_t prior = {};
    unsigned accepted = 0, corrections = 0;
    for (unsigned trial = 0; trial < 100; ++trial) {
        coffee_pump_flow_settings_t s = {
            1, static_cast<uint16_t>((trial % 21) * 250), 1.5f, .16f, .1f, .05f, 6, 10000, 3000};
        original::coffee_pump_flow_learner_t a = {};
        coffee_pump_flow_learner_t b = {};
        original::coffee_pump_flow_error_t ea = {};
        coffee_pump_flow_error_t eb = {};
        static_assert(sizeof a == sizeof b, "learner ABI");
        if (trial % 9 == 0) prior.covariance_nk = NAN;
        if (trial == 97) prior.independent_observations = UINT32_MAX;
        original::upstream_coffee_pump_flow_learner_reset(&a, trial, 1, 0, &prior, &s);
        coffee_pump_flow_learner_reset(&b, trial, 1, 0, &prior, &s);
        assert(!memcmp(&a, &b, sizeof a));
        uint64_t now = 10000000;
        for (unsigned i = 1; i <= 1000; ++i) {
            now += i % 367 == 0 ? 501000 : (i % 7 ? 100000 : 90000);
            unsigned epoch = i / 499, seq = i % 113 ? i : i - 1;
            float flow = 0.1f + (word() % 980) / 100.f;
            int pressure = i % 223 ? word() % 9000 : 9700;
            float observed = i % 167 ? (word() % 1020) / 100.f : NAN;
#define PREDICT_ARGS flow, pressure, now, seq, trial, 1, epoch, i % 401 != 0, i > 8, i % 271 == 0
            assert(original::upstream_coffee_pump_flow_learner_record_prediction(&a, PREDICT_ARGS) ==
                   coffee_pump_flow_learner_record_prediction(&b, PREDICT_ARGS));
#undef PREDICT_ARGS
            uint64_t at = now + 200000 - word() % 7600000;
            float xa = -1, xb = -1, za = -1, zb = -1;
            assert(original::upstream_coffee_pump_flow_history_at(&a, at, &xa, &za) ==
                   coffee_pump_flow_history_at(&b, at, &xb, &zb));
            same(xa, xb);
            same(za, zb);
            uint64_t received = now + (word() % 50001);
#define ERROR_ARGS &model, &s, &prior, observed, received, 10500000, 9500
            bool corrected = coffee_pump_flow_error_observe(&eb, &b, ERROR_ARGS);
            assert(corrected == original::upstream_coffee_pump_flow_error_observe(&ea, &a, ERROR_ARGS));
#undef ERROR_ARGS
            corrections += corrected;
            assert(!memcmp(&ea, &eb, sizeof ea));
#define UPDATE_ARGS &s, observed, received, 10500000, 9500, 10.f, trial, 1, epoch, seq, i % 163 != 0, i % 89 == 0
            bool learned = coffee_pump_flow_learner_update(&b, UPDATE_ARGS);
            assert(learned == original::upstream_coffee_pump_flow_learner_update(&a, UPDATE_ARGS));
#undef UPDATE_ARGS
            accepted += learned;
            assert(!memcmp(&a, &b, sizeof a));
        }
        coffee_pump_flow_learning_state_t next = {};
        assert(original::upstream_coffee_pump_flow_learner_promote(&a, &s, &next));
        assert(coffee_pump_flow_learner_promote(&b, &s, &prior));
        assert(!memcmp(&next, &prior, sizeof next));
    }
    assert(accepted && corrections);
    printf("PASS 100,000 pump observations, %u QR updates, %u flow corrections\n",
           accepted, corrections);
}

static void compare_controller() {
    coffee_pump_flow_model_t m = {};
    m.flow_valid = m.pressure_valid = 1;
    for (unsigned j = 0; j < 10; ++j) {
        m.flow_cg_s[j] = 100 * (j + 1);
        m.pressure_mbar[j] = 1200 * (j + 1);
    }
    unsigned guards = 0, tracking = 0, releases = 0;
    for (unsigned trial = 0; trial < 500; ++trial) {
        original::coffee_pump_flow_controller_t a = {};
        coffee_pump_flow_controller_t b = {};
        original::coffee_pump_flow_handoff_detector_t da = {};
        coffee_pump_flow_handoff_detector_t db = {};
        static_assert(sizeof a == sizeof b, "controller ABI");
        coffee_pump_flow_settings_t s = {}, old = {};
        coffee_pump_flow_settings_default(&s);
        original::upstream_coffee_pump_flow_settings_default(&old);
        assert(coffee_pump_flow_settings_equal(&s, &old));
        if (trial % 41 == 0) s.enabled = 0;
        if (trial % 67 == 0) s.delay_ms = 5001;
        float output = trial % 37 == 0 ? NAN : 36.0f;
        uint8_t current = word() % 101;
        original::upstream_coffee_pump_flow_controller_begin_shot(&a, &s, output, 28, current);
        coffee_pump_flow_controller_begin_shot(&b, &s, output, 28, current);
        assert(!memcmp(&a, &b, sizeof a));
        for (unsigned i = 1; i <= 200; ++i) {
            uint64_t now = 10000000 + i * 100000;
            uint64_t at = now - (i % 23 ? word() % 80000 : 500001);
            uint64_t pressure_at = now - (i % 13 ? 10000 : 600000);
            unsigned seq = i % 17 ? i : i - 1;
            int pressure = word() % 10500;
            int reported = int(word() % 1101) - 25;
            uint64_t ta = 0, tb = 0;
#define HANDOFF_ARGS &s, 1.25f, 10400000, now, seq, pressure_at, pressure, i % 3 != 0, true, true, seq, at, reported
            bool ramp = coffee_pump_flow_handoff_observe(&db, HANDOFF_ARGS, &tb);
            assert(ramp == original::upstream_coffee_pump_flow_handoff_observe(&da, HANDOFF_ARGS, &ta));
            assert(ta == tb);
#undef HANDOFF_ARGS
            if (i == 61) {
                original::upstream_coffee_pump_flow_controller_suspend_manual(&a, current);
                coffee_pump_flow_controller_suspend_manual(&b, current);
            }
            if (i == 82 || i == 134) {
                original::upstream_coffee_pump_flow_controller_handback(&a, current, now);
                coffee_pump_flow_controller_handback(&b, current, now);
            }
            if (i % 37 == 0) {
                a.error.received_us = b.error.received_us = now;
                a.error.log_ratio = b.error.log_ratio = (int(word() % 601) - 300) / 100.f;
            }
            uint8_t xa = 255, xb = 255;
            const auto *model = i % 41 ? &m : nullptr;
#define OBS_ARGS i < 200, i == 130, current, true, now, 1, 1, i % 31 ? 1 : 2, i % 17 != 0, i % 11 != 0, i / 123, seq, at, reported, now
#define GUARD_ARGS 1, i % 29 != 0, pressure, model, seq, pressure_at, ramp, i % 7 != 0, current, i % 9 != 0, ta
            assert(original::upstream_coffee_pump_flow_controller_observe(&a, OBS_ARGS, &xa, GUARD_ARGS) ==
                   coffee_pump_flow_controller_observe(&b, OBS_ARGS, &xb, GUARD_ARGS));
#undef OBS_ARGS
#undef GUARD_ARGS
            assert(xa == xb && !memcmp(&a, &b, sizeof a));
            current = xb;
            guards += b.pressure_limited;
            releases += b.pressure_release_seen;
            tracking += b.state == COFFEE_PUMP_FLOW_TRACKING && !b.pressure_limited;
        }
    }
    assert(guards && releases && tracking);
    printf("PASS 100,000 pump decisions, %u pressure-limited, %u releases, %u tracking\n",
           guards, releases, tracking);
}

static void compare_admission() {
    // All single-bit mutations of a full 16-stage plan, including the
    // duration mask and unused rule slots, against the wire validator.
    coffee_profile_program_t program = {};
    program.version = COFFEE_RECIPE_PROFILE_VERSION;
    program.stage_count = COFFEE_RECIPE_PROFILE_STAGES;
    program.finish_count = 1;
    program.finish[0] = {COFFEE_PROFILE_CUP_WEIGHT, 0, COFFEE_PROFILE_FINISH, 0, 36};
    for (unsigned i = 0; i < program.stage_count; ++i) {
        auto &s = program.stages[i];
        s.pump = i % 5;
        s.end = s.pump == 0 ? 0 : 7;
        s.axis = COFFEE_PROFILE_STAGE_TIME;
        s.span = 3;
        s.temperature_c = 93;
        s.exit_count = 1;
        s.exits[0] = {COFFEE_PROFILE_STAGE_TIME, 0, COFFEE_PROFILE_ADVANCE, 0, 3};
        if (s.pump == COFFEE_PROFILE_PUMP_TIME) program.count_time_from[i] = (1U << i) - 1;
    }
    assert(coffee_profile_program_valid(&program));
    unsigned rejected = 0;
    for (size_t i = 0; i < sizeof program * 8; ++i) {
        auto &byte = reinterpret_cast<unsigned char *>(&program)[i / 8];
        byte ^= 1U << (i % 8);
        bool valid = coffee_profile_program_valid(&program);
        assert(valid == original::upstream_coffee_profile_program_valid(&program));
        if (valid) same(coffee_profile_yield_target(&program),
                        original::upstream_coffee_profile_yield_target(&program));
        rejected += !valid;
        byte ^= 1U << (i % 8);
    }
    assert(rejected);
    printf("PASS %zu recipe bit flips including %u rejected programs\n", sizeof program * 8, rejected);

    original::coffee_preinfusion_controller_t a = {};
    coffee_preinfusion_controller_t b = {};
    static_assert(sizeof a == sizeof b, "preinfusion ABI");
    for (unsigned i = 0; i < 1000; ++i) {
        // Include timeout, pressure precisely at the deadline, optional
        // pressurized hold, early termination and overflowing clocks.
        uint64_t now = i % 29 == 0 ? UINT64_MAX - 1000 :
            i % 19 == 0 ? UINT64_MAX - 30000001 : 1234567;
        float hold = i % 3 == 0 ? 0.0f : 2.45f;
        float bloom = i % 23 == 0 ? NAN : 4.5f;
#define BEGIN_ARGS true, 26, 3000, bloom, now, hold
        bool ok = coffee_preinfusion_begin(&b, BEGIN_ARGS);
        assert(ok == original::upstream_coffee_preinfusion_begin(&a, BEGIN_ARGS));
#undef BEGIN_ARGS
        assert(!memcmp(&a, &b, sizeof a));
        if (!ok) continue;
        for (unsigned step = 0; step < 100; ++step) {
            uint64_t t = now + step * 500000ULL;
            if (t < now) break;
            int pressure = step >= i % 72 ? 3000 : 2999;
#define OBSERVE_ARGS step != i % 80, t, i % 11 != 0, i % 17 != 0, pressure, bloom, hold
            assert(original::upstream_coffee_preinfusion_observe(&a, OBSERVE_ARGS) ==
                   coffee_preinfusion_observe(&b, OBSERVE_ARGS));
#undef OBSERVE_ARGS
            if (step == 50) {
                original::upstream_coffee_preinfusion_stop_request_failed(&a);
                coffee_preinfusion_stop_request_failed(&b);
            }
            assert(!memcmp(&a, &b, sizeof a));
        }
    }
    puts("PASS 1,000 preinfusion sequences with timeout and clock boundaries");
}

int main() {
    compare_admission();
    compare_controller();
    compare_learning();
    for (unsigned i = 0; i < 100000; ++i) {
        coffee_pump_flow_model_t m = {};
        m.flow_valid = i % 23 == 0 ? 0 : 1;
        m.pressure_valid = i % 37 == 0 ? 0 : 1;
        for (unsigned j = 0; j < COFFEE_PUMP_FLOW_CALIBRATION_POINTS; ++j) {
            m.flow_cg_s[j] = j < i % 11 ? 0 : word() % 1600;
            m.pressure_mbar[j] = word() % 15001;
        }
        float drive = static_cast<int>(word() % 15001) / 100.0f - 25.0f;
        float pressure = static_cast<int>(word() % 20001) - 1000.0f;
        float target = static_cast<int>(word() % 2001) / 100.0f - 2.0f;
        float exponent = (word() % 1001) / 100.0f;
        float coefficient = (word() % 205) / 100.0f;
        if (i % 5 == 0) drive = (i % 11) * 10.0f;
        if (i % 7 == 0) pressure = m.pressure_mbar[i % 10];
        if (i % 19 == 0) target = m.flow_cg_s[i % 10] / 100.0f;
        if (i % 41 == 0) drive = NAN;
        if (i % 67 == 0) pressure = INFINITY;
        if (i % 53 == 0) target = NAN;
        if (i % 71 == 0) exponent = -INFINITY;
        if (i % 79 == 0) coefficient = NAN;
        const uint16_t limit = word() % 16001;
        const auto *model = i % 83 == 0 ? nullptr : &m;
#define COMPARE(name, ...) same(original::upstream_coffee_pump_flow_model_##name(__VA_ARGS__), \
                                coffee_pump_flow_model_##name(__VA_ARGS__))
        COMPARE(valid, model);
        COMPARE(zero_flow_drive, m);
        COMPARE(flow_at, model, drive);
        COMPARE(pressure_drive, model, pressure);
        COMPARE(inverse_flow, model, target);
        COMPARE(max_flow, model);
        COMPARE(predict, model, drive, pressure, exponent, coefficient);
        COMPARE(target_drive, model, target, pressure, exponent, coefficient);
        COMPARE(estimated_opv_mbar, model);
        COMPARE(effective_pressure_limit_mbar, model, limit);
#undef COMPARE
    }
    puts("PASS 100,000 calibration curves and 1,000,000 pump model comparisons");
}
