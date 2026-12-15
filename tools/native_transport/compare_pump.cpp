// Compiled by tools.check_rust_parity against both the linked Rust library
// and the original header selected from Git.
#include "pump_flow_model.hpp"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#undef COFFEE_PUMP_FLOW_MODEL_HPP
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

int main() {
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
