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

int main() {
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
