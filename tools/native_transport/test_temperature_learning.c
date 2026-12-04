#include "brew_runtime.h"
#include "temperature_learning.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

static float fit_test_delayed_water(const float *water, uint32_t index,
                                    float delay_s) {
    const float time_s = (float)index - delay_s;
    if (time_s <= 0.0f) return water[0];
    const uint32_t before = (uint32_t)floorf(time_s);
    if (before >= 119U) return water[119U];
    const float fraction = time_s - (float)before;
    return water[before] + (water[before + 1U] - water[before]) * fraction;
}

static void test_one_trace_fit_recovers_known_gain_and_delay(void) {
    float heater[120] = {};
    float water[120] = {};
    float temperature[120] = {};
    uint32_t excitation = 0x13579bdfU;
    for (uint32_t index = 0; index < 120U; ++index) {
        water[index] = index < 60U ? 0.0f : 1.3f;
        if (index < 30U) {
            heater[index] = 0.4f;
        } else {
            excitation = excitation * 1664525U + 1013904223U;
            heater[index] = 0.15f +
                (float)((excitation >> 24) & 0xffU) / 255.0f * 0.8f;
        }
    }
    float heater_lag = 0.4f;
    float water_lag = 0.0f;
    float raw_temperature = 94.0f;
    const float heater_a = expf(-1.0f / 18.4408f);
    const float water_a = expf(-1.0f / 19.6286f);
    for (uint32_t index = 0; index < 120U; ++index) {
        const float delayed_heater = index >= 17U ? heater[index - 17U] : 0.4f;
        const float delayed_water = fit_test_delayed_water(water, index, 7.344f);
        heater_lag = heater_a * heater_lag +
            (1.0f - heater_a) * delayed_heater;
        water_lag = water_a * water_lag +
            (1.0f - water_a) * delayed_water;
        const float cooling = expf(-4.18f / 998.2186313f * water_lag);
        raw_temperature = 22.0f + (raw_temperature - 22.0f) * cooling +
            0.8474f * (heater_lag - 0.0389380531f);
        temperature[index] = raw_temperature;
    }

    coffee_temperature_model_fit_t best = {};
    uint32_t second_rmse = UINT32_MAX;
    for (uint32_t delay_ms = 0; delay_ms <= 30000U; delay_ms += 1000U) {
        coffee_temperature_model_fit_workspace_t workspace = {};
        coffee_temperature_model_fit_reset(&workspace, delay_ms, 31000000ULL);
        for (uint32_t index = 0; index < 120U; ++index) {
            coffee_shot_thermal_sample_t sample = {};
            sample.phase = index < 30U ? COFFEE_SHOT_THERMAL_PRE_CONTEXT :
                index < 60U ? COFFEE_SHOT_THERMAL_LOADING :
                              COFFEE_SHOT_THERMAL_EXTRACTION;
            sample.sensor_temperature_valid = 1U;
            sample.display_offset_valid = 1U;
            sample.sensor_temperature_milli_c =
                (int32_t)lrintf(temperature[index] * 1000.0f);
            sample.heater_actual_valid = 1U;
            sample.heater_actual_permille =
                (int32_t)lrintf(heater[index] * 1000.0f);
            sample.heater_request_valid = index >= 30U;
            sample.heater_owner_id = index >= 30U ?
                COFFEE_BREW_OWNER_ID : 0U;
            sample.heater_request_permille =
                (int32_t)lrintf(heater[index] * 1000.0f);
            sample.water_load_valid = 1U;
            sample.water_load_milli_g_s =
                (int32_t)lrintf(water[index] * 1000.0f);
            coffee_temperature_model_fit_observe(&workspace,
                1000000ULL + (uint64_t)index * 1000000ULL, &sample);
        }
        coffee_temperature_model_fit_t candidate = {};
        if (coffee_temperature_model_fit_finish(&workspace, &candidate)) {
            if (best.reason != COFFEE_THERMAL_FIT_ACCEPTED ||
                candidate.rmse_milli_c < best.rmse_milli_c) {
                if (best.reason == COFFEE_THERMAL_FIT_ACCEPTED)
                    second_rmse = best.rmse_milli_c;
                best = candidate;
            } else if ((uint32_t)candidate.rmse_milli_c < second_rmse) {
                second_rmse = (uint32_t)candidate.rmse_milli_c;
            }
        }
    }
    assert(best.reason == COFFEE_THERMAL_FIT_ACCEPTED);
    assert(best.heater_delay_ms >= 16000U &&
           best.heater_delay_ms <= 18000U);
    assert(best.heater_gain_micro_c_s > 760000U &&
           best.heater_gain_micro_c_s < 930000U);
    assert(best.support_count > 2U && (second_rmse == UINT32_MAX ||
           second_rmse > (uint32_t)best.rmse_milli_c + 1U));

    coffee_temperature_model_fit_workspace_t missing_workspace = {};
    coffee_temperature_model_fit_reset(&missing_workspace, 17000U, 31000000ULL);
    for (uint32_t index = 0; index < 120U; ++index) {
        coffee_shot_thermal_sample_t sample = {};
        sample.phase = index < 30U ? COFFEE_SHOT_THERMAL_PRE_CONTEXT :
            index < 60U ? COFFEE_SHOT_THERMAL_LOADING :
                          COFFEE_SHOT_THERMAL_EXTRACTION;
        sample.sensor_temperature_valid = 1U;
        sample.display_offset_valid = 1U;
        sample.sensor_temperature_milli_c =
            (int32_t)lrintf(temperature[index] * 1000.0f);
        sample.heater_actual_valid = 1U;
        sample.heater_actual_permille =
            (int32_t)lrintf(heater[index] * 1000.0f);
        sample.heater_request_valid = index >= 30U;
        sample.heater_owner_id = index >= 30U ?
            COFFEE_BREW_OWNER_ID : 0U;
        sample.heater_request_permille = 500;
        sample.water_load_valid = 1U;
        sample.water_load_milli_g_s =
            (int32_t)lrintf(water[index] * 1000.0f);
        if (index == 60U) sample.lost_before = 1U;
        coffee_temperature_model_fit_observe(&missing_workspace,
            1000000ULL + (uint64_t)index * 1000000ULL, &sample);
    }
    coffee_temperature_model_fit_t missing_fit = {};
    assert(!coffee_temperature_model_fit_finish(&missing_workspace,
        &missing_fit));
    assert(missing_fit.reason == COFFEE_THERMAL_FIT_MISSING_INPUT);
}


int main(void) {
    test_one_trace_fit_recovers_known_gain_and_delay();
    puts("PASS recorded thermal trace fit and missing-input rejection");
    return 0;
}
