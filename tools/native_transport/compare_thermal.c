// Feed the same admitted sensor and actuator samples to the upstream
// integrator and the Rust implementation. Compare both caches and the
// full rolling history as well as the temperatures returned to the PID.
#include "brew_thermal.h"
#include "data_plane.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "upstream_thermal.h"

static void update(thermal_model_state_t *model, const coffee_brew_runtime_snapshot_t *snapshot,
                   float heater_duty, float water_g_s, bool heater_valid, bool water_valid) {
    const coffee_brew_input_t *input = &snapshot->input;
#include "upstream_integrate.h"
}

static void same(float a, float b) {
    assert((isnan(a) && isnan(b)) || !memcmp(&a, &b, sizeof a));
}

int main(void) {
    static thermal_model_state_t a, b;
    unsigned valid = 0, cached = 0;
    for (unsigned trial = 0; trial < 20; ++trial) {
        memset(&a, 0, sizeof a);
        a.params_initialized = a.request_active = 1;
        a.heater_delay_us = trial == 19 ? 30000000 : trial * 1512013;
        a.heater_tau_us = THERMAL_HEATER_TAU_SEED_US;
        a.water_delay_us = THERMAL_WATER_DELAY_SEED_US;
        a.water_tau_us = THERMAL_WATER_TAU_SEED_US;
        a.planned_water_g_s = 1.65f;
        a.target_raw_c = 93.5f;
        a.gain_c_s = THERMAL_HEATER_GAIN_C_S;
        a.normal_brew_start_us = 103000000;
        a.planned_end_us = 140000000;
        b = a;
        coffee_brew_runtime_snapshot_t snapshot = {0};
        coffee_brew_input_t *input = &snapshot.input;
        input->now_us = 100000000;
        const uint64_t start = 105000000, end = 108000000;
        for (unsigned i = 0; i < 1000; ++i) {
            input->now_us += i == 511 ? 500001 : (i % 5 == 0 ? 50000 : 125000);
            uint64_t now = input->now_us;
            if (i % 3 != 1) {
                input->sensor_rx_us = now - 218;
                input->sensor_temperature_c = 90 + (i % 113) / 10.0f;
            }
            float heater = (i * 13 % 1001) / 1000.f;
            float water = (i * 31 % 12345) / 1000.f;
            bool hv = i % 479 != 13, wv = i % 113 != 61;
            update(&a, &snapshot, heater, water, hv, wv);
            coffee_thermal_update(&b, now, input->sensor_rx_us, input->sensor_temperature_c,
                                  heater, water, hv, wv);
            float x = -1, y = -1, u = -1, v = -1;
            bool coast = thermal_off_now_coast_peak(&a, now, &x, &u);
            bool actual = coffee_thermal_coast(&b, now, &y, &v);
            if (coast != actual)
                fprintf(stderr, "coast trial %u sample %u expected %d got %d delay %u head %u count %u\n",
                        trial, i, coast, actual, b.heater_delay_us, b.history_head, b.history_count);
            assert(coast == actual);
            same(x, y);
            same(u, v);
            valid += coast;
            cached += a.projection_valid && now < a.projection_valid_until_us;
            same(thermal_project_at_heater_delay(&a, now, start, end),
                 coffee_thermal_project(&b, now, start, end));
            same(thermal_feedforward_demand(&a, now, start, end),
                 coffee_thermal_feedforward(&b, now, start, end));
            assert(!memcmp(&a, &b, sizeof a));
        }
    }
    assert(valid && valid < 20000 && cached);
    printf("PASS 20,000 live thermal updates, %u cache hits, %u coast estimates\n",
           cached, valid);
}
