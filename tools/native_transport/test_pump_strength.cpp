#include "brew_pump_decision.hpp"
#include "brew_observations.hpp"
#include "pump_strength_protocol.h"
#include "cores3_port_power_safety.hpp"
#include "brew_safety.h"

#include <stdio.h>
#include <string.h>

#define CHECK(value) do { \
    if (!(value)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #value); \
        return 1; \
    } \
} while (0)

#define FLOW_CHECK(value) do { \
    if (!(value)) { \
        fprintf(stderr, "FLOW FAIL line %d: %s\n", __LINE__, #value); \
        return false; \
    } \
} while (0)

static bool test_native_flow_controller() {
    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    FLOW_CHECK(state.flow_enabled && state.flow_delay_ms == 2750 &&
               state.flow_revision == 0);
    FLOW_CHECK(fabsf(state.flow_settings.drive_exponent - 1.7822627f) < 0.00001f &&
               fabsf(state.flow_settings.pressure_coefficient_per_bar -
                     0.1591696f) < 0.000001f &&
               state.flow_settings.delay_learning_rate == 0.1f &&
               state.flow_settings.log_flow_observation_noise_sd == 0.08f &&
               state.flow_settings.learning_window_shots == 10U &&
               state.flow_settings.handoff_pressure_mbar == 4000U);
    FLOW_CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 60));
    coffee_pump_flow_settings_t invalid_settings = state.flow_settings;
    invalid_settings.drive_exponent = 11.0f;
    FLOW_CHECK(!coffee_pump_strength_flow_configure_settings(
        &state, &invalid_settings, 0));
    FLOW_CHECK(state.flow_revision == 0);

    coffee_pump_strength_state_t frozen = {};
    coffee_pump_strength_init(&frozen);
    coffee_pump_strength_worker_available(&frozen, true, nullptr);
    FLOW_CHECK(coffee_pump_strength_select_recipe(&frozen, "espresso", 1, 60));
    coffee_pump_flow_settings_t future = frozen.flow_settings;
    future.delay_ms = 2750U;
    future.handoff_pressure_mbar = 4500U;
    FLOW_CHECK(coffee_pump_strength_flow_configure_settings(
        &frozen, &future, 0U));
    FLOW_CHECK(coffee_pump_strength_begin_shot(&frozen, "next-shot",
        "espresso", 1, 60));
    const coffee_pump_flow_settings_t active = frozen.flow.settings;
    coffee_pump_flow_learning_state_t learned = {};
    coffee_pump_flow_learning_state_default(&future, &learned);
    learned.mean_drive_exponent = 2.1f;
    learned.mean_pressure_coefficient_per_bar = 0.2f;
    learned.delay_ms = 1250U;
    FLOW_CHECK(!coffee_pump_strength_flow_learning_promote(&frozen,
        "next-shot", 1U, 1U, &learned));
    FLOW_CHECK(coffee_pump_strength_flow_learning_promote(&frozen,
        "previous-shot", 1U, 1U, &learned));
    FLOW_CHECK(frozen.flow.settings.drive_exponent == active.drive_exponent &&
        frozen.flow.settings.pressure_coefficient_per_bar ==
            active.pressure_coefficient_per_bar &&
        frozen.flow.settings.handoff_pressure_mbar ==
            active.handoff_pressure_mbar &&
        frozen.flow.delay_ms == active.delay_ms &&
        frozen.flow_settings.drive_exponent == 2.1f &&
        frozen.flow_settings.pressure_coefficient_per_bar == 0.2f &&
        frozen.flow_delay_ms == 1250U);
    FLOW_CHECK(!coffee_pump_strength_flow_learning_promote(&frozen,
        "previous-shot", 0U, 1U, &learned));
    future = frozen.flow_settings;
    future.drive_exponent = 1.5f;
    future.handoff_pressure_mbar = 5000U;
    FLOW_CHECK(coffee_pump_strength_flow_configure_settings(
        &frozen, &future, 1U) && frozen.flow_revision == 2U &&
        frozen.flow.settings.drive_exponent == active.drive_exponent &&
        frozen.flow.settings.handoff_pressure_mbar ==
            active.handoff_pressure_mbar);

    coffee_pump_flow_model_t model = {};
    model.flow_valid = 1;
    model.pressure_valid = 1;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        model.flow_cg_s[index] = static_cast<uint16_t>((index + 1U) * 100U);
        model.pressure_mbar[index] = index < 5U ?
            static_cast<uint16_t>((index + 1U) * 1600U) : 10000U;
    }
    FLOW_CHECK(fabsf(coffee_pump_flow_model_flow_at(&model, 25.0f) - 2.5f) <
               0.001f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_inverse_flow(&model, 2.5f) -
                     25.0f) < 0.001f);
    FLOW_CHECK(coffee_pump_flow_model_max_flow(&model) == 10.0f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_pressure_drive(&model, 10000.0f) -
                     60.0f) < 0.001f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_pressure_drive(&model,
                     10001.0f) - 60.0f) < 0.001f);
    const float expected_flow = 10.0f * powf(0.8f,
        state.flow_settings.drive_exponent) * expf(-
        state.flow_settings.pressure_coefficient_per_bar * 10.0f);
    const float flow_below_h_point = coffee_pump_flow_model_predict(&model,
        80.0f, 1330.0f, state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float flow_at_h_point = coffee_pump_flow_model_predict(&model,
        80.0f, 1331.0f, state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float flow_above_h_point = coffee_pump_flow_model_predict(&model,
        80.0f, 1332.0f, state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_predict(&model, 80.0f,
                     10000.0f, state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) -
                     expected_flow) < 0.001f);
    FLOW_CHECK(flow_below_h_point > flow_at_h_point &&
               flow_at_h_point > flow_above_h_point &&
               flow_below_h_point - flow_above_h_point < 0.01f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_target_drive(&model,
                     expected_flow, 10000.0f,
                     state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) -
                     80.0f) < 0.001f);
    FLOW_CHECK(coffee_pump_flow_model_predict(&model, 100.0f, 0.0f,
                     state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) == 10.0f);
    FLOW_CHECK(coffee_pump_flow_model_predict(&model, 80.0f, 11193.0f,
                     state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) > 0.0f);
    coffee_pump_flow_model_t measured_model = {};
    measured_model.flow_valid = measured_model.pressure_valid = 1U;
    const uint16_t measured_flow[10] =
        {0, 0, 0, 0, 299, 706, 931, 960, 1053, 995};
    const uint16_t measured_pressure[10] =
        {887, 655, 439, 1331, 1251, 1110, 830, 4934, 11170, 11193};
    for (uint8_t index = 0; index < 10U; ++index) {
        measured_model.flow_cg_s[index] = measured_flow[index];
        measured_model.pressure_mbar[index] = measured_pressure[index];
    }
    FLOW_CHECK(coffee_pump_flow_model_flow_at(&measured_model, 40.0f) == 0.0f);
    FLOW_CHECK(coffee_pump_flow_model_max_flow(&measured_model) == 10.53f);
    FLOW_CHECK(coffee_pump_flow_model_predict(&measured_model, 100.0f, 0.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar) == 10.53f);
    const float measured_below = coffee_pump_flow_model_predict(
        &measured_model, 80.0f, 1330.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float measured_at = coffee_pump_flow_model_predict(
        &measured_model, 80.0f, 1331.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float measured_above = coffee_pump_flow_model_predict(
        &measured_model, 80.0f, 1332.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    FLOW_CHECK(measured_below > measured_at && measured_at > measured_above &&
               measured_below - measured_above < 0.01f);
    const float target_drive = coffee_pump_flow_model_target_drive(
        &measured_model, 1.33f, 1331.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    FLOW_CHECK(target_drive > 0.0f && target_drive < 100.0f &&
        fabsf(coffee_pump_flow_model_predict(&measured_model, target_drive,
            1331.0f, state.flow_settings.drive_exponent,
            state.flow_settings.pressure_coefficient_per_bar) - 1.33f) <
            0.001f);
    FLOW_CHECK(coffee_pump_flow_model_estimated_opv_mbar(&measured_model) ==
        11193 && coffee_pump_flow_model_effective_pressure_limit_mbar(
            &measured_model, 12000) == 10693);
    FLOW_CHECK(coffee_pump_flow_model_predict(&measured_model, 100.0f, 11193.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar) > 0.0f);
    model.flow_cg_s[2] = 150U;
    FLOW_CHECK(coffee_pump_flow_model_flow_at(&model, 30.0f) == 2.0f &&
               model.flow_cg_s[2] == 150U);
    model.flow_cg_s[2] = 300U;

    // Compare scale evidence with delayed, acknowledged drive/pressure history.
    // A constant multiplicative error should converge without accumulating a
    // volume deficit, and must never change the permanent model or posterior.
    coffee_pump_flow_settings_t error_settings = state.flow_settings;
    error_settings.delay_ms = 1500U;
    coffee_pump_flow_learning_state_t error_prior = {};
    error_prior.valid = 1;
    const auto frozen_error_settings = error_settings;
    const auto frozen_error_prior = error_prior;
    coffee_pump_flow_learner_t error_history = {};
    coffee_pump_flow_error_t error = {};
    uint32_t error_sequence = 0;
    for (uint64_t at = 1000000ULL; at <= 12000000ULL; at += 100000ULL) {
        const float drive = 60.0f + 15.0f * sinf(at / 1000000.0f);
        const int32_t pressure = 3000 + static_cast<int32_t>(
            1000.0f * cosf(at / 1000000.0f));
        (void)coffee_pump_flow_learner_record_prediction(&error_history,
            coffee_pump_flow_model_flow_at(&model, drive), pressure, at,
            ++error_sequence, 1, 1, 1, true, true, false);
        if (at < 3000000ULL || at % 500000ULL != 0U) continue;
        float source_flow = 0.0f, source_pressure = 0.0f;
        FLOW_CHECK(coffee_pump_flow_history_at(&error_history,
            at - 1500000ULL, &source_flow, &source_pressure));
        const float observed = 1.10f * 10.0f * powf(source_flow / 10.0f,
            error_settings.drive_exponent) * expf(
                -error_settings.pressure_coefficient_per_bar * source_pressure / 1000.0f);
        FLOW_CHECK(coffee_pump_flow_error_observe(&error, &error_history,
            &model, &error_settings, &error_prior, observed, at,
            1500000ULL, 9500));
    }
    FLOW_CHECK(fabsf(expf(error.log_ratio) - 1.10f) < 0.002f &&
        error.variance > 0.0f && error.variance < 0.0064f);
    const auto accepted_error = error;
    FLOW_CHECK(!coffee_pump_flow_error_observe(&error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 1500000ULL, 9500));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12100000ULL, 1500000ULL, 9500));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&error, &error_history,
        &model, &error_settings, &error_prior, NAN, 12500000ULL, 1500000ULL, 9500));
    coffee_pump_flow_error_t unqualified_error = {};
    FLOW_CHECK(!coffee_pump_flow_error_observe(&unqualified_error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 11000000ULL, 9500));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&unqualified_error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 1500000ULL, 1000));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&unqualified_error, nullptr,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 1500000ULL, 9500));
    FLOW_CHECK(memcmp(&error, &accepted_error, sizeof(error)) == 0 &&
        memcmp(&error_settings, &frozen_error_settings, sizeof(error_settings)) == 0 &&
        memcmp(&error_prior, &frozen_error_prior, sizeof(error_prior)) == 0);
    coffee_pump_flow_error_t low_noise = {}, high_noise = {};
    FLOW_CHECK(coffee_pump_flow_error_observe(&low_noise, &error_history,
        &model, &error_settings, &error_prior, 2.0f, 12000000ULL, 1500000ULL, 9500));
    error_settings.log_flow_observation_noise_sd = 0.4f;
    FLOW_CHECK(coffee_pump_flow_error_observe(&high_noise, &error_history,
        &model, &error_settings, &error_prior, 2.0f, 12000000ULL, 1500000ULL, 9500));
    FLOW_CHECK(fabsf(high_noise.log_ratio) < fabsf(low_noise.log_ratio));

    coffee_pump_flow_handoff_detector_t handoff = {};
    uint64_t detected_handoff_us = 0U;
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 450000U, 1U, 400000U,
        4500, true, true, true, 1U, 400000U, 150, &detected_handoff_us));
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 500000U, 2U, 500000U,
        3999, true, false, false, 0U, 0U, 0, &detected_handoff_us));
    FLOW_CHECK(coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 600000U, 3U, 600000U,
        4000, true, false, false, 0U, 0U, 0, &detected_handoff_us) &&
        detected_handoff_us == 600000U);
    FLOW_CHECK(coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 700000U, 4U, 700000U,
        0, false, true, true, 1U, 700000U, 200,
        &detected_handoff_us) && detected_handoff_us == 600000U);
    coffee_pump_flow_handoff_reset(&handoff);
    FLOW_CHECK(!handoff.complete && handoff.complete_us == 0U);
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 800000U, 800000U, 1U, 700000U,
        4500, true, true, true, 1U, 700000U, 150,
        &detected_handoff_us));
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 800000U, 1500000U, 2U, 800000U,
        3000, true, true, true, 2U, 800000U, 120,
        &detected_handoff_us));
    FLOW_CHECK(coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 800000U, 900000U, 3U, 900000U,
        3000, true, true, true, 3U, 900000U, 120,
        &detected_handoff_us) && detected_handoff_us == 900000U);

    coffee_pump_flow_settings_t settings = state.flow_settings;
    coffee_pump_flow_controller_t flow = {};
    coffee_pump_flow_controller_begin_shot(&flow, &settings,
        36.0f, 30.0f, 60);
    uint8_t requested = 60;
    bool changed = coffee_pump_flow_controller_observe(&flow, true, false,
        60, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 2100000ULL, 100,
        2100000ULL, &requested, 1, true, 0, nullptr);
    FLOW_CHECK(!changed && requested == 60 &&
        flow.state == COFFEE_PUMP_FLOW_CALIBRATION_MISSING &&
        flow.reason == COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING);
    flow = {};
    coffee_pump_flow_controller_begin_shot(&flow, &settings,
        36.0f, 30.0f, 60);
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2100000ULL, &requested, 0U, true, 0, &model, 1, 2100000ULL,
        false);
    FLOW_CHECK(!changed && requested == 60 && !flow.ramp_complete);
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2167000ULL, &requested, 0U, true, 0, &model, 2, 2167000ULL, false);
    /* The brew owner now samples this controller on its common 200 ms cycle;
     * the former nested rate gate no longer holds the previous pressure time. */
    FLOW_CHECK(!changed && requested == 60 && flow.last_control_us == 2167000ULL);
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2180000ULL, &requested, 0U, true, 0, &model, 3, 2180000ULL,
        true, true, 60U, true, 2180000ULL);
    FLOW_CHECK(changed && requested == static_cast<uint8_t>(
        floorf(flow.target_drive_percent + 0.5f)) &&
        isfinite(flow.predicted_flow_g_s) && !flow.pressure_limited &&
        flow.last_control_us == 2180000ULL &&
        flow.state == COFFEE_PUMP_FLOW_TRACKING);

    const auto frozen_control_settings = flow.settings;
    flow.error.log_ratio = logf(1.2f);
    flow.error.received_us = 2180000ULL;
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 2, 2500000ULL, 144,
        2500000ULL, &requested, 1, true, 0, &model, 4, 2500000ULL,
        true, true, 60U);
    FLOW_CHECK(changed && flow.flow_error_percent == 20 &&
        requested == static_cast<uint8_t>(floorf(coffee_pump_flow_model_target_drive(
            &model, flow.target_g_s / 1.2f, 0.0f, settings.drive_exponent,
            settings.pressure_coefficient_per_bar) + 0.5f)));
    flow.error.log_ratio = logf(0.8f);
    (void)coffee_pump_flow_controller_observe(&flow, true, false, 60,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 3, 2800000ULL, 96,
        2800000ULL, &requested, 1, true, 0, &model, 5, 2800000ULL,
        true, true, 60U);
    FLOW_CHECK(flow.flow_error_percent == -20 &&
        requested > coffee_pump_flow_model_target_drive(&model, flow.target_g_s,
            0.0f, settings.drive_exponent, settings.pressure_coefficient_per_bar) &&
        memcmp(&flow.settings, &frozen_control_settings, sizeof(flow.settings)) == 0);

    coffee_pump_flow_controller_t late_scale = {};
    coffee_pump_flow_controller_begin_shot(&late_scale, &settings,
        36.0f, 30.0f, 60U);
    changed = coffee_pump_flow_controller_observe(&late_scale, true, false,
        60U, false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2100000ULL, &requested, 7U, true, 0, &model, 1U, 2100000ULL,
        false);
    FLOW_CHECK(!changed && !late_scale.epoch_invalidated &&
        late_scale.state == COFFEE_PUMP_FLOW_RAMPING);
    changed = coffee_pump_flow_controller_observe(&late_scale, true, false,
        60U, false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2180000ULL, &requested, 7U, true, 0, &model, 2U, 2180000ULL,
        true, true, 60U, true, 2180000ULL);
    FLOW_CHECK(changed && late_scale.ramp_complete &&
        !late_scale.epoch_invalidated &&
        late_scale.last_control_us == 2180000ULL);
    changed = coffee_pump_flow_controller_observe(&late_scale, true, false,
        requested, false, 0U, 7U, 0U, 7U, true, true, 1U, 1U,
        2500000ULL, 30, 2500000ULL, &requested, 7U, true, 0, &model,
        3U, 2500000ULL, true, true, requested, true, 2180000ULL);
    FLOW_CHECK(!late_scale.epoch_invalidated && late_scale.observed_valid &&
        late_scale.last_sample_us == 2500000ULL &&
        late_scale.state == COFFEE_PUMP_FLOW_TRACKING);

    coffee_pump_flow_controller_t changed_epoch = {};
    coffee_pump_flow_controller_begin_shot(&changed_epoch, &settings,
        36.0f, 30.0f, 60U);
    uint8_t epoch_requested = 60U;
    changed = coffee_pump_flow_controller_observe(&changed_epoch, true, false,
        epoch_requested, true, 1000000ULL, 5U, 5U, 5U, true, true, 1U,
        1U, 2100000ULL, 30, 2100000ULL, &epoch_requested, 5U, true, 0,
        &model, 1U, 2100000ULL, true, true, epoch_requested, true,
        2100000ULL);
    FLOW_CHECK(changed_epoch.ramp_complete && !changed_epoch.epoch_invalidated &&
        changed_epoch.last_control_us == 2100000ULL);
    changed = coffee_pump_flow_controller_observe(&changed_epoch, true, false,
        epoch_requested, true, 1000000ULL, 6U, 5U, 6U, true, true, 2U,
        2U, 2400000ULL, 30, 2400000ULL, &epoch_requested, 5U, true, 0,
        &model, 2U, 2400000ULL, true, true, epoch_requested, true,
        2100000ULL);
    FLOW_CHECK(!changed_epoch.epoch_invalidated && changed_epoch.observed_valid &&
        changed_epoch.last_sample_generation == 2U && changed_epoch.last_control_us == 2400000ULL);

    coffee_pump_flow_controller_t changed_generation = {};
    coffee_pump_flow_controller_begin_shot(&changed_generation, &settings,
        36.0f, 30.0f, 60U);
    epoch_requested = 60U;
    (void)coffee_pump_flow_controller_observe(&changed_generation, true, false,
        epoch_requested, true, 1000000ULL, 5U, 5U, 5U, true, true, 1U,
        1U, 2100000ULL, 30, 2100000ULL, &epoch_requested, 5U, true, 0,
        &model, 1U, 2100000ULL, true, true, epoch_requested, true,
        2100000ULL);
    changed = coffee_pump_flow_controller_observe(&changed_generation, true,
        false, epoch_requested, true, 1000000ULL, 5U, 5U, 5U, true, true,
        2U, 2U, 2400000ULL, 30, 2400000ULL, &epoch_requested, 5U, true,
        0, &model, 2U, 2400000ULL, true, true, epoch_requested, true,
        2100000ULL);
    FLOW_CHECK(!changed_generation.epoch_invalidated && changed_generation.observed_valid &&
        changed_generation.last_sample_generation == 2U && changed_generation.last_control_us == 2400000ULL);

    changed = coffee_pump_flow_controller_observe(&flow, true, false, 38,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 2100000ULL, 100,
        2300000ULL, &requested, 1, true, 8900, &model, 4, 2300000ULL, true);
    FLOW_CHECK(changed && requested < 38 && flow.pressure_limited &&
        flow.target_drive_percent < 38.0f &&
        flow.reason == COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING &&
        isnan(flow.predicted_flow_g_s));
    const uint8_t backed_off = requested;
    changed = coffee_pump_flow_controller_observe(&flow, true, false,
        backed_off, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        2100000ULL, 100, 2367000ULL, &requested, 1, true, 8700, &model,
        4, 2367000ULL, true);
    FLOW_CHECK(!changed && flow.pressure_limited);
    changed = coffee_pump_flow_controller_observe(&flow, true, false,
        backed_off, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        2100000ULL, 100, 2500000ULL, &requested, 1, true, 8700, &model,
        5, 2500000ULL, true);
    FLOW_CHECK(flow.pressure_limited && requested < backed_off);
    FLOW_CHECK(!coffee_pump_flow_controller_observe(&flow, true, false, requested,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 2, 2800000ULL, 100,
        2800000ULL, &requested, 1, false, 0, &model, 8, 2800000ULL, true) &&
        flow.reason == COFFEE_PUMP_FLOW_REASON_PRESSURE_STALE);

    // Use the Pinoro crossing with a higher pending request to distinguish it from the ACK.
    coffee_pump_flow_settings_t recovery_settings = settings;
    recovery_settings.drive_exponent = 1.800155f;
    recovery_settings.pressure_coefficient_per_bar = 0.187882f;
    coffee_pump_flow_controller_t recovery = {};
    coffee_pump_flow_controller_begin_shot(&recovery, &recovery_settings,
        40.0f, 25.0f, 75);
    uint8_t recovery_drive = 75;
    uint64_t recovery_us = 2000000ULL;
    uint32_t recovery_sequence = 0;
    auto recovery_step = [&](int32_t pressure_mbar, uint8_t acknowledged) {
        recovery_us += 240000ULL;
        ++recovery_sequence;
        (void)coffee_pump_flow_controller_observe(&recovery, true, false,
            recovery_drive, true, 1000000ULL, 1, 1, 1, true, true,
            1, recovery_sequence, recovery_us, 100, recovery_us,
            &recovery_drive, 1, true, pressure_mbar, &measured_model,
            recovery_sequence, recovery_us, true, true, acknowledged);
    };
    recovery.error.log_ratio = logf(0.5f);
    recovery.error.received_us = recovery_us;
    recovery_step(9110, 69);
    for (unsigned i = 0; i < 8; ++i) recovery_step(9000, recovery_drive);
    FLOW_CHECK(recovery.pressure_limited && recovery_drive == 60);
    recovery_step(8455, recovery_drive);
    FLOW_CHECK(!recovery.pressure_limited && recovery_drive == 69);
    recovery.error.log_ratio = logf(0.95f);
    recovery_step(7058, recovery_drive);
    FLOW_CHECK(recovery_drive == 64);
    recovery_step(9110, recovery_drive);
    FLOW_CHECK(recovery.pressure_limited && recovery_drive < 64);
    recovery.error.log_ratio = logf(0.5f);
    recovery_step(8455, recovery_drive);
    FLOW_CHECK(recovery_drive == 69);
    coffee_pump_flow_controller_begin_shot(&recovery, &recovery_settings,
        75.0f, 25.0f, 75);
    FLOW_CHECK(recovery.error.received_us == 0 && recovery.error.log_ratio == 0.0f &&
        recovery.error.variance == 0.0f && recovery.flow_error_percent == 0);
    recovery_drive = 75;
    recovery_step(8455, recovery_drive);
    FLOW_CHECK(recovery_drive == 100);

    coffee_pump_flow_settings_t long_learned_delay = settings;
    long_learned_delay.delay_ms = 5000U;
    coffee_pump_flow_controller_t delay_alignment = {};
    coffee_pump_flow_controller_begin_shot(&delay_alignment,
        &long_learned_delay, 36.0f, 30.0f, 60);
    changed = coffee_pump_flow_controller_observe(&delay_alignment, true,
        false, 60, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        1100000ULL, 100, 1200000ULL, &requested, 1, true, 0, &model,
        1, 1200000ULL, false);
    FLOW_CHECK(!changed && requested == 60 &&
        delay_alignment.state == COFFEE_PUMP_FLOW_RAMPING &&
        delay_alignment.delay_ms == 5000U);
    changed = coffee_pump_flow_controller_observe(&delay_alignment, true,
        false, requested, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        1100000ULL, 100, 1267000ULL, &requested, 1, true, 0, &model,
        2, 1267000ULL, false);
    /* The common brew cycle owns the cadence; the fresh pressure identity is
     * no longer held behind the controller's former second rate gate. */
    FLOW_CHECK(!changed && delay_alignment.last_pressure_sequence == 2U &&
        delay_alignment.last_control_us == 1267000ULL);
    changed = coffee_pump_flow_controller_observe(&delay_alignment, true,
        false, requested, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        1100000ULL, 100, 1400000ULL, &requested, 1, true, 0, &model,
        3, 1400000ULL, false);
    FLOW_CHECK(!changed && requested == 60 &&
        delay_alignment.delay_ms == 5000U);

    coffee_pump_flow_controller_t low_drive = {};
    coffee_pump_flow_settings_t pressure_settings = settings;
    coffee_pump_flow_controller_begin_shot(&low_drive, &pressure_settings,
        36.0f, 30.0f, 20);
    low_drive.last_control_us = 2000000ULL;
    const float plateau_cap = coffee_pump_flow_model_pressure_drive(
        &model, 8800.0f) - 1.0f;
    FLOW_CHECK(plateau_cap > 20.0f);
    changed = coffee_pump_flow_controller_observe(&low_drive, true, false,
        20, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 2100000ULL, 100,
        2100000ULL, &requested, 1, true, 8900, &model, 1, 2100000ULL, true);
    FLOW_CHECK(changed && low_drive.pressure_limited && requested < 20 &&
        low_drive.target_drive_percent < 20.0f &&
        isnan(low_drive.predicted_flow_g_s) &&
        low_drive.last_control_us == 2100000ULL);

    coffee_pump_flow_controller_t ack_lag = {};
    coffee_pump_flow_settings_t ack_settings = state.flow_settings;
    coffee_pump_flow_controller_begin_shot(&ack_lag, &ack_settings,
        36.0f, 30.0f, 80);
    ack_lag.output_percent = 80.0f;
    requested = 80;
    changed = coffee_pump_flow_controller_observe(&ack_lag, true, false,
        80, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 1100000ULL, 100,
        1200000ULL, &requested, 1, true, 9200, &model, 1, 1200000ULL, true,
        true, 20);
    FLOW_CHECK(changed && ack_lag.pressure_limited &&
        ack_lag.target_drive_percent < 20.0f && requested <= 20 &&
        ack_lag.output_percent < 20.0f);
    const float first_ack_lag_output = ack_lag.output_percent;
    changed = coffee_pump_flow_controller_observe(&ack_lag, true, false,
        20, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 1100000ULL, 100,
        1267000ULL, &requested, 1, true, 9200, &model, 2, 1267000ULL, true,
        true, 20);
    FLOW_CHECK(changed && requested < 20 &&
        ack_lag.last_pressure_sequence == 2U &&
        ack_lag.last_control_us == 1267000ULL);
    changed = coffee_pump_flow_controller_observe(&ack_lag, true, false,
        20, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 1100000ULL, 100,
        1400000ULL, &requested, 1, true, 9200, &model, 3, 1400000ULL, true,
        true, 20);
    FLOW_CHECK(changed && requested < 20 && requested <= 20 &&
        ack_lag.output_percent < first_ack_lag_output);

    auto observe_qualified_flow = [&](coffee_pump_flow_controller_t *candidate,
        uint64_t sample_us, uint32_t sequence, int32_t flow_cg_s,
        bool flow_valid, uint64_t now_us) {
        uint8_t desired = 60U;
        (void)coffee_pump_flow_controller_observe(candidate, true, false,
            desired, false, 0U, 1U, 0U, 1U, true, flow_valid, 1U,
            sequence, sample_us, flow_cg_s, now_us, &desired, 0U, true,
            3000, &model, sequence, sample_us, true, true, desired, true,
            1000000ULL);
    };
    coffee_pump_flow_controller_t qualified = {};
    coffee_pump_flow_controller_begin_shot(&qualified, &settings,
        36.0f, 30.0f, 60U);
    observe_qualified_flow(&qualified, 1000000ULL, 1U, 30, true, 1000000ULL);
    FLOW_CHECK(!qualified.learning_qualified &&
        qualified.learning_flow_since_us == 1000000ULL);
    observe_qualified_flow(&qualified, 1250000ULL, 2U, 30, true, 1250000ULL);
    observe_qualified_flow(&qualified, 1500000ULL, 3U, 30, true, 1500000ULL);
    observe_qualified_flow(&qualified, 1750000ULL, 4U, 30, true, 1750000ULL);
    FLOW_CHECK(!qualified.learning_qualified);
    observe_qualified_flow(&qualified, 2000000ULL, 5U, 30, true, 2000000ULL);
    FLOW_CHECK(qualified.learning_qualified &&
        qualified.learning_qualified_us == 2000000ULL &&
        !coffee_pump_flow_controller_learning_prediction_allowed(
            &qualified, true, 1999999ULL) &&
        coffee_pump_flow_controller_learning_prediction_allowed(
            &qualified, true, 2000000ULL) &&
        !coffee_pump_flow_controller_learning_prediction_allowed(
            &qualified, false, 2000000ULL));

    coffee_pump_flow_controller_t reset_qualification = {};
    coffee_pump_flow_controller_begin_shot(&reset_qualification, &settings,
        36.0f, 30.0f, 60U);
    observe_qualified_flow(&reset_qualification, 1000000ULL, 1U, 30,
        true, 1000000ULL);
    observe_qualified_flow(&reset_qualification, 1250000ULL, 2U, 20,
        true, 1250000ULL);
    FLOW_CHECK(reset_qualification.learning_flow_since_us == 0U);
    observe_qualified_flow(&reset_qualification, 1500000ULL, 3U, 30,
        true, 1500000ULL);
    observe_qualified_flow(&reset_qualification, 1750000ULL, 4U, 30,
        false, 1750000ULL);
    FLOW_CHECK(reset_qualification.learning_flow_since_us == 0U);
    observe_qualified_flow(&reset_qualification, 2000000ULL, 5U, 30,
        true, 2000000ULL);
    observe_qualified_flow(&reset_qualification, 2500000ULL, 6U, 30,
        true, 2500000ULL);
    observe_qualified_flow(&reset_qualification, 2500000ULL, 6U, 30,
        true, 3100000ULL);
    FLOW_CHECK(reset_qualification.learning_flow_since_us == 0U);
    observe_qualified_flow(&reset_qualification, 3250000ULL, 7U, 30,
        true, 3250000ULL);
    observe_qualified_flow(&reset_qualification, 3500000ULL, 8U, 30,
        true, 3500000ULL);
    observe_qualified_flow(&reset_qualification, 3750000ULL, 9U, 30,
        true, 3750000ULL);
    observe_qualified_flow(&reset_qualification, 4000000ULL, 10U, 30,
        true, 4000000ULL);
    FLOW_CHECK(!reset_qualification.learning_qualified &&
        !coffee_pump_flow_controller_learning_prediction_allowed(
            &reset_qualification, true, 4250000ULL));
    observe_qualified_flow(&reset_qualification, 4250000ULL, 11U, 30,
        true, 4250000ULL);
    FLOW_CHECK(reset_qualification.learning_qualified &&
        reset_qualification.learning_qualified_us == 4250000ULL);

    coffee_pump_flow_learning_state_t gate_prior = {};
    coffee_pump_flow_learning_state_default(&settings, &gate_prior);
    coffee_pump_flow_learner_t gated_learner = {};
    coffee_pump_flow_learner_reset(&gated_learner, 1U, 1U, 1U,
        &gate_prior, &settings);
    const bool early_prediction_allowed =
        coffee_pump_flow_controller_learning_prediction_allowed(
            &reset_qualification, true, 4249999ULL);
    FLOW_CHECK(!early_prediction_allowed &&
        !coffee_pump_flow_learner_record_prediction(&gated_learner, 2.0f,
            3000, 4249999ULL, 1U, 1U, 1U, 1U, early_prediction_allowed,
            true, false) && gated_learner.history_count == 0U);
    FLOW_CHECK(coffee_pump_flow_learner_record_prediction(&gated_learner,
        2.0f, 3000, 4250000ULL, 2U, 1U, 1U, 1U,
        coffee_pump_flow_controller_learning_prediction_allowed(
            &reset_qualification, true, 4250000ULL), true, false) &&
        gated_learner.history_count == 1U);
    observe_qualified_flow(&reset_qualification, 4500000ULL, 12U, 0,
        true, 4500000ULL);
    FLOW_CHECK(reset_qualification.learning_qualified &&
        reset_qualification.learning_qualified_us == 4250000ULL);

    coffee_pump_flow_learner_t learner = {};
    settings = state.flow_settings;
    settings.delay_ms = 1500U;
    settings.delay_learning_rate = 1.0f;
    coffee_pump_flow_learning_state_t prior = {};
    coffee_pump_flow_learning_state_default(&settings, &prior);
    prior.mean_drive_exponent = 1.2f;
    prior.mean_pressure_coefficient_per_bar = 0.4f;
    coffee_pump_flow_learner_reset(&learner, 1, 1, 1, &prior, &settings);
    const float known_exponent = 1.9f;
    const float known_pressure = 0.12f;
    const uint16_t known_delay_ms = 1500U;
    const auto drive_at_us = [](uint64_t at_us) {
        const float seconds = static_cast<float>(at_us - 1000000ULL) /
            1000000.0f;
        return 62.0f + 20.0f * sinf(seconds * 0.37f) +
            9.0f * sinf(seconds * 0.91f + 0.3f);
    };
    const auto pressure_at_us = [](uint64_t at_us) {
        const float seconds = static_cast<float>(at_us - 1000000ULL) /
            1000000.0f;
        return 1850.0f + 620.0f * sinf(seconds * 0.23f + 0.7f) +
            280.0f * sinf(seconds * 0.61f + 0.1f);
    };
    uint32_t pressure_sequence = 0;
    uint32_t scale_sequence = 0;
    uint64_t next_scale_us = 1050000ULL;
    uint32_t offered_scale_samples = 0;
    for (uint64_t pressure_us = 1000000ULL; pressure_us <= 80000000ULL;
         pressure_us += 66667ULL) {
        const float pressure_mbar = pressure_at_us(pressure_us);
        const float free_flow = coffee_pump_flow_model_flow_at(&model,
            drive_at_us(pressure_us));
        (void)coffee_pump_flow_learner_record_prediction(&learner, free_flow,
            static_cast<int32_t>(pressure_mbar), pressure_us,
            ++pressure_sequence, 1, 1, 1, true, true, false);
        while (pressure_us >= next_scale_us) {
            const uint64_t source_us = next_scale_us -
                static_cast<uint64_t>(known_delay_ms) * 1000ULL;
            float source_flow = 0.0f;
            float source_pressure = 0.0f;
            if (coffee_pump_flow_history_at(&learner, source_us,
                    &source_flow, &source_pressure)) {
                const float observed = 10.0f *
                    powf(source_flow / 10.0f, known_exponent) *
                    expf(-known_pressure * source_pressure / 1000.0f);
                ++offered_scale_samples;
                (void)coffee_pump_flow_learner_update(&learner, &settings,
                    observed, next_scale_us, 6000000ULL, 9500, 10.0f,
                    1, 1, 1, ++scale_sequence, true, false);
            }
            next_scale_us += 100000ULL;
        }
    }
    // Collect sufficient statistics, keeping every active coefficient fixed.
    FLOW_CHECK(learner.candidate.mean_drive_exponent == prior.mean_drive_exponent &&
        learner.candidate.mean_pressure_coefficient_per_bar == prior.mean_pressure_coefficient_per_bar &&
        learner.candidate.covariance_nn == prior.covariance_nn &&
        learner.shot_fit.observations > 20U &&
        learner.shot_fit.observations * 3U < offered_scale_samples);
    const float *moments = learner.shot_fit.moments[known_delay_ms / 250U];
    FLOW_CHECK(fabsf(moments[2] - known_exponent * moments[0] -
        known_pressure * moments[1]) < 0.001f &&
        fabsf(moments[4] - known_pressure * moments[3]) < 0.002f);
    coffee_pump_flow_learning_state_t promoted = {};
    FLOW_CHECK(coffee_pump_flow_learner_promote(&learner, &settings,
        &promoted) && promoted.completed_shots == 1U &&
        promoted.covariance_nn == prior.covariance_nn &&
        promoted.delay_ms == prior.delay_ms);

    coffee_pump_flow_learner_t masked = {};
    settings.delay_ms = 1000U;
    coffee_pump_flow_learning_state_t masked_prior = {};
    coffee_pump_flow_learning_state_default(&settings, &masked_prior);
    coffee_pump_flow_learner_reset(&masked, 2, 1, 1, &masked_prior,
                                   &settings);
    uint32_t mask_pressure_sequence = 0;
    const auto record_mask_sample = [&](uint64_t at_us, int32_t pressure,
                                        bool excluded) {
        (void)coffee_pump_flow_learner_record_prediction(&masked, 5.0f,
            pressure, at_us, ++mask_pressure_sequence, 2, 1, 1, true,
            true, excluded);
    };
    record_mask_sample(1000000ULL, 1000, false);
    record_mask_sample(1066667ULL, 1000, false);
    record_mask_sample(1133334ULL, 10700, true);
    const uint8_t feature_count_after_pulse = masked.history_count;
    const uint8_t pressure_count_after_pulse = masked.pressure_history_count;
    FLOW_CHECK(feature_count_after_pulse == 1U &&
               pressure_count_after_pulse == 3U);
    record_mask_sample(1133334ULL, 10700, true);
    FLOW_CHECK(masked.history_count == feature_count_after_pulse &&
               masked.pressure_history_count == pressure_count_after_pulse);
    record_mask_sample(1200001ULL, 1000, false);
    record_mask_sample(1266668ULL, 1000, false);
    float masked_flow = 0.0f;
    float masked_pressure = 0.0f;
    FLOW_CHECK(!coffee_pump_flow_history_at(&masked, 1150000ULL,
        &masked_flow, &masked_pressure));
    FLOW_CHECK(!coffee_pump_flow_pressure_window_clear(&masked,
        1100000ULL, 1150000ULL, 10693));

    coffee_pump_flow_learner_t bracketed = {};
    uint32_t bracket_sequence = 0;
    (void)coffee_pump_flow_learner_record_prediction(&bracketed, 5.0f, 10600,
        2000000ULL, ++bracket_sequence, 3, 1, 1, true, true, false);
    (void)coffee_pump_flow_learner_record_prediction(&bracketed, 5.0f, 10800,
        2066667ULL, ++bracket_sequence, 3, 1, 1, true, true, true);
    (void)coffee_pump_flow_learner_record_prediction(&bracketed, 5.0f, 10500,
        2133334ULL, ++bracket_sequence, 3, 1, 1, true, true, false);
    FLOW_CHECK(!coffee_pump_flow_pressure_window_clear(&bracketed,
        2040000ULL, 2050000ULL, 10693));

    coffee_pump_flow_learner_t configured_limit_bracket = {};
    uint32_t configured_limit_sequence = 0;
    (void)coffee_pump_flow_learner_record_prediction(
        &configured_limit_bracket, 5.0f, 9000, 1000000ULL,
        ++configured_limit_sequence, 4, 1, 1, true, true, false);
    (void)coffee_pump_flow_learner_record_prediction(
        &configured_limit_bracket, 5.0f, 8500, 1100000ULL,
        ++configured_limit_sequence, 4, 1, 1, true, true, false);
    (void)coffee_pump_flow_learner_record_prediction(
        &configured_limit_bracket, 5.0f, 8500, 1200000ULL,
        ++configured_limit_sequence, 4, 1, 1, true, true, false);
    FLOW_CHECK(coffee_pump_flow_pressure_window_clear(
        &configured_limit_bracket, 1050000ULL, 1200000ULL, 10693));

    uint32_t mask_scale_sequence = 0U;
    for (uint64_t pressure_us = 1333335ULL; pressure_us <= 6600000ULL;
         pressure_us += 66667ULL)
        record_mask_sample(pressure_us, 1000, false);
    record_mask_sample(6600028ULL, 1000, false);
    (void)coffee_pump_flow_learner_update(&masked, &settings, 1.0f,
        6600000ULL, 1000000ULL, 10693, 10.0f, 2, 1, 1,
        ++mask_scale_sequence, true, false);
    FLOW_CHECK(masked.candidate.independent_observations == 0U);

    uint64_t next_mask_scale_us = 6700000ULL;
    uint64_t last_mask_scale_us = 6600000ULL;
    for (uint64_t pressure_us = 6666695ULL; pressure_us <= 14000000ULL;
         pressure_us += 66667ULL) {
        const bool configured_pressure_limited =
            pressure_us >= 8000000ULL && pressure_us < 8060000ULL;
        record_mask_sample(pressure_us,
            configured_pressure_limited ? 9000 : 1000,
            false);
        while (pressure_us >= next_mask_scale_us) {
            (void)coffee_pump_flow_learner_update(&masked, &settings, 1.0f,
                next_mask_scale_us, 1000000ULL, 10693, 10.0f, 2, 1, 1,
                ++mask_scale_sequence, true, false);
            last_mask_scale_us = next_mask_scale_us;
            next_mask_scale_us += 100000ULL;
        }
    }
    FLOW_CHECK(coffee_pump_flow_pressure_window_clear(&masked,
        8000000ULL, 8500000ULL, 10693));
    FLOW_CHECK(coffee_pump_flow_pressure_window_clear(&masked,
        13000000ULL, 13500000ULL, 10693));
    FLOW_CHECK(coffee_pump_flow_history_at(&masked, 13200000ULL,
        &masked_flow, &masked_pressure));

    FLOW_CHECK(masked.candidate.independent_observations > 0U &&
               masked.candidate.delay_observations == masked.shot_fit.observations);
    const uint32_t learned_before_noise =
        masked.candidate.independent_observations;
    const uint8_t history_before_noise = masked.history_count;
    (void)coffee_pump_flow_learner_update(&masked, &settings, 0.04f,
        last_mask_scale_us + 100000ULL, 1000000ULL, 10693, 10.0f, 2, 1, 1,
        ++mask_scale_sequence, true, false);
    FLOW_CHECK(masked.valid && masked.history_count == history_before_noise &&
               masked.candidate.independent_observations == learned_before_noise);

    coffee_pump_flow_learner_reset(&masked, 2, 1, 1, &masked_prior,
                                   &settings);
    pressure_sequence = 0;
    scale_sequence = 0;
    next_scale_us = 1050000ULL;
    for (uint64_t pressure_us = 1000000ULL; pressure_us <= 30000000ULL;
         pressure_us += 66667ULL) {
        const float free_flow = 5.0f;
        (void)coffee_pump_flow_learner_record_prediction(&masked, free_flow,
            2000, pressure_us, ++pressure_sequence, 2, 1, 1, true, true,
            false);
        while (pressure_us >= next_scale_us) {
            const float observed = 10.0f * powf(0.5f, 1.7f) * expf(-0.14f * 2.0f);
            (void)coffee_pump_flow_learner_update(&masked, &settings, observed,
                next_scale_us, 1000000ULL, 10693, 10.0f, 2, 1, 1,
                ++scale_sequence, true, false);
            next_scale_us += 100000ULL;
        }
    }
    FLOW_CHECK(masked.candidate.independent_observations > 0U &&
               masked.candidate.delay_observations == masked.shot_fit.observations);
    const coffee_pump_flow_learning_state_t retained_candidate = masked.candidate;
    const coffee_pump_flow_shot_fit_t retained_fit = masked.shot_fit;
    const uint8_t retained_updated = masked.updated_this_shot;
    coffee_pump_flow_learner_clear_history(&masked, 3, 4, 5);
    FLOW_CHECK(memcmp(&masked.candidate, &retained_candidate,
                      sizeof(retained_candidate)) == 0 &&
               memcmp(&masked.shot_fit, &retained_fit, sizeof(retained_fit)) == 0 &&
               masked.updated_this_shot == retained_updated &&
               masked.valid && masked.settings_revision == 3 &&
               masked.scale_generation == 4 && masked.scale_epoch == 5 &&
               masked.history_count == 0 && masked.history_next == 0 &&
               masked.pressure_history_count == 0 &&
               masked.pressure_history_next == 0 &&
               masked.last_history_us == 0 && masked.last_pressure_event_us == 0 &&
               masked.last_observation_us == 0 &&
               masked.last_learning_update_us == 0 &&
               masked.last_scale_sequence == 0 && masked.last_pressure_sequence == 0);
    float cleared_flow = 0.0f, cleared_pressure = 0.0f;
    FLOW_CHECK(!coffee_pump_flow_history_at(&masked, 30000000ULL,
                   &cleared_flow, &cleared_pressure) &&
               !coffee_pump_flow_pressure_at(&masked, 30000000ULL,
                   &cleared_pressure));
    return true;
}
#undef FLOW_CHECK

static int test_flow_enable_preserves_manual_base_and_priority(void) {
    coffee_pump_strength_state_t before_enable = {};
    coffee_pump_strength_init(&before_enable);
    coffee_pump_strength_worker_available(&before_enable, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&before_enable, "espresso", 1, 75));
    coffee_pump_strength_startup_calibration_update(&before_enable,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(coffee_pump_strength_override(&before_enable, 40, nullptr,
        before_enable.idle_generation));
    CHECK(coffee_pump_strength_flow_configure(&before_enable, true, 1000, 0));
    CHECK(before_enable.flow_enabled && before_enable.flow_revision == 1 &&
          before_enable.idle_request_valid &&
          before_enable.desired_percent == 40 &&
          before_enable.idle_apply_pending &&
          !before_enable.flow.manual_suspended);
    CHECK(coffee_pump_strength_begin_shot(&before_enable, "flow-recipe-shot",
        "espresso", 1, 75, 36.0f, 30.0f));
    CHECK(before_enable.shot_active && before_enable.flow_enabled &&
          !before_enable.active_override && before_enable.desired_percent == 40 &&
          before_enable.flow.base_percent == 40.0f &&
          before_enable.flow.output_percent == 40.0f &&
          !before_enable.flow.manual_suspended &&
          before_enable.flow.state == COFFEE_PUMP_FLOW_WAITING_FOR_ONSET);

    coffee_pump_strength_state_t after_enable = {};
    coffee_pump_strength_init(&after_enable);
    coffee_pump_strength_worker_available(&after_enable, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&after_enable, "espresso", 1, 75));
    coffee_pump_strength_startup_calibration_update(&after_enable,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(coffee_pump_strength_flow_configure(&after_enable, true, 1000, 0));
    CHECK(coffee_pump_strength_override(&after_enable, 40, nullptr,
        after_enable.idle_generation));
    CHECK(coffee_pump_strength_flow_configure(&after_enable, true, 1500,
        after_enable.flow_revision) && after_enable.idle_request_valid &&
        after_enable.desired_percent == 40);
    CHECK(coffee_pump_strength_flow_configure(&after_enable, false, 1500,
        after_enable.flow_revision) && !after_enable.flow_enabled &&
        after_enable.idle_request_valid && after_enable.desired_percent == 40);
    CHECK(coffee_pump_strength_begin_shot(&after_enable, "manual-next-shot",
        "espresso", 1, 75, 36.0f, 30.0f));
    CHECK(after_enable.active_override &&
          after_enable.active_override_percent == 40 &&
          after_enable.desired_percent == 40);
    CHECK(coffee_pump_strength_flow_configure(&after_enable, true, 1500,
        after_enable.flow_revision) && after_enable.active_override &&
        after_enable.desired_percent == 40 &&
        after_enable.flow.state == COFFEE_PUMP_FLOW_NEXT_SHOT);

    coffee_pump_strength_state_t uncertain = {};
    coffee_pump_strength_init(&uncertain);
    coffee_pump_strength_worker_available(&uncertain, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&uncertain, "espresso", 1, 75));
    coffee_pump_strength_startup_calibration_update(&uncertain,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(coffee_pump_strength_override(&uncertain, 40, nullptr,
        uncertain.idle_generation));
    coffee_pump_strength_failure(&uncertain, "set_no_ack");
    CHECK(coffee_pump_strength_flow_configure(&uncertain, true, 1000, 0) &&
          uncertain.idle_request_valid && uncertain.desired_percent == 40 &&
          uncertain.idle_apply_pending && uncertain.set_ack_uncertain &&
          uncertain.recovery_pending &&
          strcmp(uncertain.error, "set_no_ack") == 0);
    uint8_t target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(coffee_pump_strength_target_snapshot(&uncertain, &target,
        &shot_active, shot_id) && target == 40 && uncertain.recovery_pending &&
          uncertain.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(uncertain.error, "set_no_ack") == 0);
    return 0;
}

static int test_brew_flush_temporary_target_restores_and_fences_owners(void) {
    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    state.desired_valid = 1U;
    state.desired_percent = 67U;
    state.acknowledged_valid = 1U;
    state.acknowledged_percent = 67U;
    const uint32_t before_generation = state.desired_generation;
    CHECK(coffee_pump_strength_brew_flush_set(&state, true));
    CHECK(state.brew_flush_override &&
          state.desired_valid && state.desired_percent == 100U &&
          state.desired_generation != before_generation);
    uint8_t target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id) && target == 100U && !shot_active);
    CHECK(!coffee_pump_strength_override(&state, 50U, nullptr,
        state.idle_generation));
    CHECK(!coffee_pump_strength_reset(&state, nullptr,
        state.idle_generation));
    CHECK(!coffee_pump_strength_interface_request(&state,
        COFFEE_PUMP_INTERFACE_I2C, state.idle_generation));
    CHECK(coffee_pump_strength_record_set_ack(&state, 100U));
    CHECK(!coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id));

    const uint32_t flush_generation = state.desired_generation;
    CHECK(coffee_pump_strength_brew_flush_set(&state, false));
    CHECK(!state.brew_flush_override && state.desired_valid &&
          state.desired_percent == 67U && state.idle_apply_pending &&
          state.desired_generation != flush_generation);
    CHECK(coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id) && target == 67U && !shot_active);
    CHECK(coffee_pump_strength_record_set_ack(&state, 67U));
    CHECK(!coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id));

    coffee_pump_strength_state_t manual = {};
    coffee_pump_strength_init(&manual);
    coffee_pump_strength_worker_available(&manual, true, nullptr);
    manual.desired_valid = 1U;
    manual.desired_percent = 54U;
    manual.idle_request_valid = 1U;
    CHECK(!coffee_pump_strength_brew_flush_set(&manual, true) &&
          !manual.brew_flush_override && manual.desired_percent == 54U &&
          manual.idle_request_valid);

    CHECK(coffee_pump_strength_brew_flush_set(&state, true));
    CHECK(coffee_pump_strength_update_steam_mode(&state, true));
    CHECK(coffee_pump_strength_brew_flush_set(&state, false) &&
          state.desired_percent == 100U);
    CHECK(!coffee_pump_strength_brew_flush_set(&state, true));

    coffee_pump_strength_state_t shot = {};
    coffee_pump_strength_init(&shot);
    CHECK(coffee_pump_strength_begin_shot(&shot, "espresso-shot",
        "espresso", 1, 72));
    CHECK(!coffee_pump_strength_update_steam_mode(&shot, true) &&
          shot.desired_percent == 72U);
    CHECK(coffee_pump_strength_end_shot(&shot, "espresso-shot", 72U) &&
          shot.desired_percent == 100U && shot.idle_apply_pending);
    return 0;
}

static int test_idle_pump_set_and_recipe_handoff(void) {
    coffee_pump_strength_state_t uncalibrated_state = {};
    coffee_pump_strength_init(&uncalibrated_state);
    coffee_pump_strength_worker_available(&uncalibrated_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&uncalibrated_state,
        "espresso", 1, 73));
    CHECK(uncalibrated_state.desired_percent ==
              COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT &&
          !uncalibrated_state.idle_apply_pending);
    const uint32_t boot_idle_generation = uncalibrated_state.idle_generation;
    const uint32_t boot_desired_generation = uncalibrated_state.desired_generation;
    CHECK(!coffee_pump_strength_override(&uncalibrated_state, 40, nullptr,
                                        boot_idle_generation) &&
          !coffee_pump_strength_reset(&uncalibrated_state, nullptr,
                                      boot_idle_generation) &&
          uncalibrated_state.idle_generation == boot_idle_generation &&
          uncalibrated_state.desired_generation == boot_desired_generation &&
          !uncalibrated_state.idle_request_valid &&
          !uncalibrated_state.idle_apply_pending &&
          !uncalibrated_state.pending_override);
    uint8_t boot_target = 0;
    bool boot_shot_active = false;
    char boot_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(!coffee_pump_strength_target_snapshot(&uncalibrated_state,
        &boot_target, &boot_shot_active, boot_shot_id));
    coffee_brew_input_t boot_idle_input = {};
    boot_idle_input.last_gicar_rx_us = 1100000U;
    boot_idle_input.last_lcc_rx_us = 1100000U;
    boot_idle_input.original_lcc_rx_us = 1100000U;
    boot_idle_input.brew_button_rx_us = 1100000U;
    boot_idle_input.steam_button_rx_us = 1100000U;
    boot_idle_input.hot_water_button_rx_us = 1100000U;
    boot_idle_input.gicar_known = 1;
    boot_idle_input.lcc_known = 1;
    boot_idle_input.original_lcc_known = 1;
    boot_idle_input.steam_mode_known = 1;
    boot_idle_input.timer_state = 2;
    CHECK(coffee_brew_startup_prime_safe(&boot_idle_input, 1200000U,
        false, uncalibrated_state.idle_request_valid ||
            uncalibrated_state.idle_apply_pending,
        uncalibrated_state.active_override, uncalibrated_state.reset_once));

    PumpOwner startup;
    coffee_pump_link_status_t boot_link = {};
    coffee_drive_init(&startup, &boot_link);
    CHECK(boot_link.selected_interface_mode == COFFEE_PUMP_INTERFACE_UART);
    CHECK(!coffee_drive_observe_idle(&startup, &boot_idle_input, COFFEE_SHOT_LIVE_TAIL, 1200000));
    CHECK(coffee_drive_observe_idle(&startup, &boot_idle_input, COFFEE_SHOT_LIVE_IDLE, 1200000));
    CHECK(!coffee_drive_observe_idle(&startup, &boot_idle_input, COFFEE_SHOT_LIVE_IDLE, 1200001));
    CHECK(coffee_drive_worker_created(&startup, true));
    CHECK(!coffee_drive_observe_idle(&startup, &boot_idle_input, COFFEE_SHOT_LIVE_IDLE, 1800000));
    PumpOwner failed;
    coffee_drive_init(&failed, &boot_link);
    CHECK(!coffee_drive_worker_created(&failed, false));
    coffee_pump_strength_status_t failure = {};
    coffee_drive_status(&failed, &failure);
    CHECK(!failure.worker_available && !strcmp(failure.error, "task_create"));

    coffee_pump_strength_state_t idle_state = {};
    coffee_pump_strength_init(&idle_state);
    coffee_pump_strength_worker_available(&idle_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&idle_state, "espresso", 1, 73));
    coffee_pump_strength_startup_calibration_update(&idle_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 50, true, 0, nullptr);
    CHECK(idle_state.desired_percent == 100 && idle_state.idle_apply_pending);

    CHECK(coffee_pump_strength_record_set_ack(&idle_state, 100) &&
          idle_state.acknowledged_valid &&
          idle_state.acknowledged_percent == 100 &&
          !idle_state.idle_apply_pending);

    const uint32_t default_generation = idle_state.desired_generation;
    CHECK(coffee_pump_strength_select_recipe(&idle_state, "lungo", 2, 58));
    CHECK(idle_state.selected_percent == 58 && idle_state.desired_percent == 100 &&
          idle_state.desired_generation == default_generation &&
          !idle_state.idle_apply_pending);
    uint8_t idle_target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(!coffee_pump_strength_target_snapshot(&idle_state, &idle_target,
        &shot_active, shot_id));

    const uint32_t idle_scope = idle_state.idle_generation;
    CHECK(coffee_pump_strength_override(&idle_state, 50, nullptr, idle_scope));
    CHECK(idle_state.idle_request_valid && idle_state.idle_apply_pending &&
          !idle_state.pending_override && idle_state.desired_percent == 50 &&
          !coffee_pump_strength_override(&idle_state, 55, nullptr, idle_scope));
    CHECK(coffee_pump_strength_target_snapshot(&idle_state, &idle_target,
        &shot_active, shot_id) && idle_target == 50 && !shot_active);

    CHECK(coffee_pump_strength_record_set_ack(&idle_state, 50) &&
          idle_state.startup_calibration_valid &&
          idle_state.idle_request_valid && !idle_state.idle_apply_pending &&
          !idle_state.pending_override && idle_state.desired_percent == 50 &&
          idle_state.readiness == COFFEE_PUMP_STRENGTH_READY &&
          idle_state.acknowledged_valid &&
          idle_state.acknowledged_percent == 50);

    const uint32_t recipe_scope = idle_state.idle_generation;
    CHECK(coffee_pump_strength_reset(&idle_state, nullptr, recipe_scope) &&
          !idle_state.idle_request_valid && idle_state.idle_apply_pending &&
          idle_state.desired_percent == 100 && !idle_state.pending_override);
    CHECK(coffee_pump_strength_record_set_ack(&idle_state, 100));
    CHECK(!idle_state.idle_apply_pending && !idle_state.idle_request_valid &&
          idle_state.desired_percent == 100 && idle_state.acknowledged_percent == 100);

    coffee_pump_strength_state_t race_state = {};
    coffee_pump_strength_init(&race_state);
    coffee_pump_strength_worker_available(&race_state, true, nullptr);
    CHECK(coffee_pump_strength_flow_configure(&race_state, false, 1000, 0));
    CHECK(coffee_pump_strength_select_recipe(&race_state, "espresso", 1, 72));
    coffee_pump_strength_startup_calibration_update(&race_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(coffee_pump_strength_override(&race_state, 50, nullptr,
        race_state.idle_generation));
    const uint32_t stale_idle_generation = race_state.desired_generation;
    CHECK(coffee_pump_strength_begin_shot(&race_state, "idle-race-shot", "espresso", 1, 72));
    CHECK(coffee_pump_strength_record_set_ack(&race_state, 50));
    CHECK(race_state.shot_active &&
          strcmp(race_state.shot_id, "idle-race-shot") == 0 &&
          race_state.active_override &&
          race_state.active_override_percent == 50 &&
          !race_state.idle_request_valid &&
          !race_state.idle_apply_pending && race_state.desired_percent == 50 &&
          race_state.desired_generation != stale_idle_generation &&
          race_state.acknowledged_valid && race_state.acknowledged_percent == 50);
    CHECK(!coffee_pump_strength_target_snapshot(&race_state, &idle_target, &shot_active, shot_id));
    CHECK(coffee_pump_strength_end_shot(&race_state, "idle-race-shot") &&
          race_state.calibration_ready && race_state.frequency_valid &&
          race_state.frequency_hz == 49 && !race_state.reset_once &&
          race_state.idle_apply_pending && race_state.desired_percent == 100);

    BrewPumpDecisionScratch unconfirmed = {};
    auto &failed_state = unconfirmed.candidate;
    coffee_pump_strength_init(&failed_state);
    coffee_pump_strength_worker_available(&failed_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&failed_state, "espresso", 1, 73));
    coffee_pump_strength_startup_calibration_update(&failed_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    failed_state.acknowledged_valid = 1;
    failed_state.acknowledged_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    failed_state.idle_apply_pending = 1;
    coffee_pump_strength_failure(&failed_state, "set_no_ack");
    CHECK(failed_state.idle_apply_pending && failed_state.startup_calibration_valid &&
          failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    CHECK(coffee_pump_strength_target_snapshot(&failed_state, &idle_target,
        &shot_active, shot_id) && idle_target == 100);
    CHECK(coffee_pump_strength_flow_configure(&failed_state, true, 0,
        failed_state.flow_revision));
    CHECK(coffee_pump_strength_begin_shot(&failed_state, "latched-shot",
        "espresso", 1, 73, 40.0f, 30.0f));
    CHECK(failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    CHECK(coffee_pump_strength_reset(&failed_state, "latched-shot", 0) &&
          failed_state.set_ack_uncertain && failed_state.reset_once &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    coffee_brew_runtime_snapshot_t shot = {};
    shot.input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    shot.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    strcpy(shot.shot_live.shot_id, "latched-shot");
    shot.shot_live.start_monotonic_us = 1000000U;
    shot.shot_live.shot_scale_epoch = shot.shot_live.scale_flow_epoch = 1;
    auto &measurement = shot.pump_measurements;
    measurement.scale_generation = measurement.scale_flow_epoch = 1;
    measurement.scale_valid = measurement.scale_flow_valid = 1;
    measurement.reported_flow_cg_s = 400;
    measurement.pressure_valid = measurement.pressure_fresh = 1;
    for (uint32_t sample = 0; sample < 15; ++sample) {
        shot.input.now_us = measurement.scale_received_us = 1100000U + sample * 100000U;
        measurement.pressure_received_us = shot.input.now_us;
        measurement.pressure_sequence = sample + 1;
        measurement.scale_sequence = sample + 1;
        coffee_brew_pump_decision_calculate(&unconfirmed, &shot);
    }
    CHECK(failed_state.desired_percent == 73 &&
          failed_state.flow.state == COFFEE_PUMP_FLOW_CALIBRATION_MISSING &&
          failed_state.flow.reason ==
              COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING &&
          failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    CHECK(coffee_pump_strength_end_shot(&failed_state, "latched-shot") &&
          failed_state.desired_percent == 100 &&
          failed_state.idle_apply_pending && failed_state.set_ack_uncertain &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    CHECK(coffee_pump_strength_begin_shot(&failed_state, "recovery-next-shot",
        "espresso", 1, 61, 40.0f, 30.0f) &&
          failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0 &&
          failed_state.desired_percent == 61);
    CHECK(coffee_pump_strength_record_set_ack(&failed_state, 61) &&
          !failed_state.set_ack_uncertain && !failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_READY &&
          failed_state.error[0] == '\0');
    CHECK(!coffee_pump_strength_target_snapshot(&failed_state, &idle_target,
        &shot_active, shot_id));
    return 0;
}

static int test_preinfusion_stage_contract() {
    coffee_preinfusion_controller_t controller = {};
    CHECK(coffee_preinfusion_begin(&controller, true, 26, 3000, 5.0f,
                                   1000000U));
    CHECK(controller.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(controller.acquisition_deadline_us == 31000000U);
    CHECK(!coffee_preinfusion_observe(&controller, true, 2000000U,
        true, true, 2500, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(coffee_preinfusion_observe(&controller, true, 2100000U,
        true, true, 3000, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BLOOM &&
          controller.bloom_start_us == 2100000U &&
          controller.bloom_deadline_us == 7100000U);
    CHECK(!coffee_preinfusion_observe(&controller, true, 7000000U,
        false, false, 0, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BLOOM);
    CHECK(coffee_preinfusion_observe(&controller, true, 7100000U,
        false, false, 0, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BREWING &&
          controller.bloom_end_us == 7100000U &&
          controller.normal_brew_start_us == 7100000U);
    CHECK(!coffee_preinfusion_observe(&controller, true, 7200000U,
        false, false, 0, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BREWING);

    coffee_preinfusion_controller_t below_zero = {};
    CHECK(coffee_preinfusion_begin(&below_zero, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(!coffee_preinfusion_observe(&below_zero, true, 1100000U,
        true, true, -100, 5.0f));
    CHECK(below_zero.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(!coffee_preinfusion_observe(&below_zero, true, 1200000U,
        true, true, 0, 5.0f));
    CHECK(below_zero.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(coffee_preinfusion_observe(&below_zero, true, 1300000U,
        true, true, 3000, 5.0f));
    CHECK(below_zero.phase == COFFEE_PREINFUSION_BLOOM);

    coffee_preinfusion_controller_t stale = {};
    CHECK(coffee_preinfusion_begin(&stale, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(coffee_preinfusion_observe(&stale, true, 1100000U,
        true, false, 3000, 5.0f));
    CHECK(stale.phase == COFFEE_PREINFUSION_FAILED &&
          stale.failure_reason ==
            COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE);

    coffee_preinfusion_controller_t timeout = {};
    CHECK(coffee_preinfusion_begin(&timeout, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(coffee_preinfusion_observe(&timeout, true, 31000000U,
        true, true, 2999, 5.0f));
    CHECK(timeout.phase == COFFEE_PREINFUSION_FAILED &&
          timeout.failure_reason ==
            COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT);

    coffee_preinfusion_controller_t interrupted = {};
    CHECK(coffee_preinfusion_begin(&interrupted, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(coffee_preinfusion_observe(&interrupted, true, 2000000U,
        true, true, 3000, 5.0f));
    CHECK(!coffee_preinfusion_observe(&interrupted, false, 3500000U,
        false, false, 0, 5.0f));
    CHECK(interrupted.bloom_end_us == 3500000U &&
          interrupted.normal_brew_start_us == 0U);

    coffee_preinfusion_controller_t interrupted_hold = {};
    CHECK(coffee_preinfusion_begin(&interrupted_hold, true, 30, 3000,
        5.0f, 1000000U, 5.0f));
    CHECK(coffee_preinfusion_observe(&interrupted_hold, true, 2000000U,
        true, true, 3000, 5.0f, 5.0f));
    CHECK(interrupted_hold.phase == COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
          interrupted_hold.bloom_start_us == 0U);
    CHECK(!coffee_preinfusion_observe(&interrupted_hold, false, 3500000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(interrupted_hold.bloom_start_us == 0U &&
          interrupted_hold.bloom_end_us == 0U);

    coffee_preinfusion_controller_t pressure_hold = {};
    CHECK(coffee_preinfusion_begin(&pressure_hold, true, 30, 3500,
        5.0f, 1000000U, 5.0f));
    CHECK(coffee_preinfusion_observe(&pressure_hold, true, 2100000U,
        true, true, 3500, 5.0f, 5.0f));
    CHECK(pressure_hold.phase == COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
          pressure_hold.bloom_start_us == 0U &&
          pressure_hold.pressurized_bloom_deadline_us == 7100000U &&
          pressure_hold.bloom_deadline_us == 0U);
    CHECK(!coffee_preinfusion_observe(&pressure_hold, true, 7000000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(coffee_preinfusion_observe(&pressure_hold, true, 7200000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(pressure_hold.phase == COFFEE_PREINFUSION_BLOOM &&
          pressure_hold.bloom_start_us == 7200000U &&
          pressure_hold.bloom_end_us == 0U &&
          pressure_hold.bloom_deadline_us == 12200000U);
    CHECK(coffee_preinfusion_observe(&pressure_hold, true, 12200000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(pressure_hold.phase == COFFEE_PREINFUSION_BREWING &&
          pressure_hold.bloom_end_us == 12200000U &&
          pressure_hold.normal_brew_start_us == 12200000U);
    return 0;
}

static int test_preinfusion_pump_phase_fences() {
    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 75));
    CHECK(coffee_pump_strength_flow_configure(&state, false, 1000, 0));
    coffee_pump_strength_startup_calibration_update(&state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    const uint32_t idle_generation = state.idle_generation;
    CHECK(coffee_pump_strength_override(&state, 42, nullptr,
                                        idle_generation));
    CHECK(coffee_pump_strength_begin_shot(&state, "preinfusion-shot",
        "espresso", 1, 75, 36.0f, 28.0f, true, 26, 3000, 5.0f,
        1000000U));
    CHECK(state.desired_percent == 26 && !state.active_override &&
          !state.idle_request_valid && !state.flow.manual_suspended &&
          state.flow.base_percent == 75.0f &&
          state.preinfusion.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(!coffee_pump_strength_override(&state, 90,
        "preinfusion-shot", 0) && state.desired_percent == 26);

    CHECK(coffee_pump_strength_preinfusion_observe(&state, 2100000U,
        true, true, 3000, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BLOOM &&
          state.desired_percent == 0);
    CHECK(!coffee_pump_strength_override(&state, 90,
        "preinfusion-shot", 0) && state.desired_percent == 0);
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 7100000U,
        false, false, 0, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
          state.desired_percent == 75 && state.flow.base_percent == 75.0f);
    CHECK(coffee_pump_strength_override(&state, 56,
        "preinfusion-shot", 0) && state.active_override &&
        state.desired_percent == 56);
    CHECK(coffee_pump_strength_end_shot(&state, "preinfusion-shot") &&
          !state.preinfusion.enabled && !state.active_override);

    CHECK(coffee_pump_strength_begin_shot(&state, "pressure-hold-shot",
        "espresso", 1, 75, 36.0f, 28.0f, true, 26, 3000, 5.0f,
        2000000U, 5.0f));
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 2500000U,
        true, true, 3000, 5.0f, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
          state.preinfusion.bloom_start_us == 0 &&
          state.desired_percent == 26 &&
          coffee_pump_strength_preinfusion_set_drive(&state, 34) &&
          state.desired_percent == 34);
    CHECK(!coffee_pump_strength_override(&state, 90,
        "pressure-hold-shot", 0) && state.desired_percent == 34);
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 7600000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BLOOM &&
          state.desired_percent == 0 &&
          state.preinfusion.bloom_start_us == 7600000U);
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 12600000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
          state.desired_percent == 75);
    return 0;
}

int main() {
    CHECK(!test_preinfusion_stage_contract());
    CHECK(!test_preinfusion_pump_phase_fences());
    if (!test_native_flow_controller()) return 1;
    CHECK(!test_brew_flush_temporary_target_restores_and_fences_owners());
    CHECK(!test_flow_enable_preserves_manual_base_and_priority());
    CHECK(!test_idle_pump_set_and_recipe_handoff());
    coffee_pump_strength_state_t error_copy_state = {};
    coffee_pump_strength_init(&error_copy_state);
    char long_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES + 5] = {};
    memset(long_error, 'E', sizeof(long_error) - 1);
    coffee_pump_strength_set_error(&error_copy_state, long_error);
    CHECK(strlen(error_copy_state.error) ==
          sizeof(error_copy_state.error) - 1 &&
          memcmp(error_copy_state.error, long_error,
                 sizeof(error_copy_state.error) - 1) == 0 &&
          error_copy_state.error[sizeof(error_copy_state.error) - 1] == '\0');
    coffee_pump_strength_set_error(&error_copy_state, "");
    CHECK(error_copy_state.error[0] == '\0');
    coffee_pump_strength_set_error(&error_copy_state, long_error);
    coffee_pump_strength_set_error(&error_copy_state, nullptr);
    CHECK(error_copy_state.error[0] == '\0');

    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    CHECK(coffee_pump_strength_flow_configure(&state, false, 1000, 0));
    CHECK(state.selected_percent == 100 && state.idle_generation == 1);
    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 63));
    CHECK(state.desired_percent == 100 && state.desired_valid);

    const uint32_t old_idle_generation = state.idle_generation;
    const uint32_t uncalibrated_generation = state.desired_generation;
    CHECK(!coffee_pump_strength_override(&state, 0, nullptr,
                                         old_idle_generation));
    CHECK(!coffee_pump_strength_reset(&state, nullptr, old_idle_generation) &&
          state.idle_generation == old_idle_generation &&
          state.desired_generation == uncalibrated_generation &&
          !state.idle_request_valid && !state.idle_apply_pending &&
          !state.pending_override);
    CHECK(!coffee_pump_strength_override(&state, 101, nullptr,
                                         state.idle_generation));

    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 2, 72));
    CHECK(state.desired_percent == 100 && !state.pending_override);
    const uint32_t new_idle_generation = state.idle_generation;
    CHECK(!coffee_pump_strength_override(&state, 0, nullptr,
                                         new_idle_generation));
    CHECK(!coffee_pump_strength_reset(&state, nullptr, new_idle_generation) &&
          !state.idle_request_valid && !state.idle_apply_pending &&
          !state.pending_override);
    const uint32_t pending_generation = state.idle_generation;
    CHECK(coffee_pump_strength_begin_shot(&state, "shot-a", "espresso", 2, 72));
    CHECK(state.shot_active && !state.pending_override &&
          !state.active_override && !state.idle_request_valid &&
          !state.idle_apply_pending && state.desired_percent == 72);
    CHECK(state.idle_generation != pending_generation);
    CHECK(!coffee_pump_strength_override(&state, 10, "other-shot", 0));
    CHECK(!coffee_pump_strength_reset(&state, "other-shot", 0));

    CHECK(COFFEE_PUMP_STRENGTH_UART_ID == 2 &&
          COFFEE_PUMP_STRENGTH_UART_BAUD == 115200 &&
          COFFEE_PUMP_STRENGTH_UART_TX_GPIO == 1 &&
          COFFEE_PUMP_STRENGTH_UART_RX_GPIO == 2 &&
          COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO == 2 &&
          COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO == 1);
    CHECK(coffee_core_s3_external_output_unsafe(
        false, false, true, false, false, true, 5000));
    CHECK(coffee_core_s3_external_output_unsafe(
        true, false, true, false, false, false, 0));
    CHECK(coffee_core_s3_external_output_unsafe(
        true, false, true, false, true, false, 0));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, true, true, false, false, true, 5000));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, false, false, false, false, true, 5000));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, false, true, true, true, false, 0));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, false, true, true, false, true, 4000));
    CHECK(coffee_core_s3_external_output_unsafe(
        true, false, true, true, false, true, 4001));
    CHECK(COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(128) == 256 &&
          COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(128) > 128 &&
          COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(0) == 0);

    CHECK(coffee_pump_strength_reset(&state, "shot-a", 0));
    CHECK(!state.active_override && state.desired_percent == 72 &&
          state.readiness == COFFEE_PUMP_STRENGTH_WAITING);
    CHECK(!state.acknowledged_valid);

    const uint32_t active_generation = state.desired_generation;
    CHECK(coffee_pump_strength_override(&state, 40, "shot-a", 0));
    CHECK(state.active_override && state.desired_percent == 40);
    const uint32_t override_generation = state.desired_generation;
    CHECK(override_generation != active_generation);
    CHECK(coffee_pump_strength_end_shot(&state, "shot-a"));
    CHECK(!state.shot_active && !state.active_override && !state.reset_once &&
          state.idle_apply_pending && state.desired_percent == 100);
    CHECK(!coffee_pump_strength_override(&state, 20, "shot-a", 0));
    CHECK(!coffee_pump_strength_override(&state, 20, nullptr,
                                         pending_generation));
    CHECK(state.selected_percent == 72);
    const uint32_t end_generation = state.desired_generation;
    CHECK(state.readiness == COFFEE_PUMP_STRENGTH_WAITING &&
          !state.reset_once && state.idle_apply_pending &&
          state.desired_percent == 100 &&
          state.desired_generation == end_generation);

    coffee_pump_strength_startup_calibration_update(&state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    const uint32_t next_idle_generation = state.idle_generation;
    CHECK(coffee_pump_strength_override(&state, 55, nullptr,
                                        next_idle_generation));
    CHECK(state.idle_request_valid && state.idle_apply_pending &&
          !state.pending_override && state.desired_percent == 55);
    CHECK(coffee_pump_strength_begin_shot(&state, "shot-b", "espresso", 2, 72));
    CHECK(state.shot_active && state.active_override &&
          state.active_override_percent == 55 &&
          !state.idle_request_valid && !state.idle_apply_pending &&
          state.desired_percent == 55 && state.shot_recipe_percent == 72);
    CHECK(coffee_pump_strength_select_recipe(&state, "lungo", 1, 58));
    CHECK(state.shot_recipe_percent == 72 && state.active_override &&
          state.desired_percent == 55 && state.selected_percent == 58);
    CHECK(!coffee_pump_strength_reset(&state, nullptr, next_idle_generation));
    CHECK(!coffee_pump_strength_end_shot(&state, "shot-a"));
    CHECK(coffee_pump_strength_end_shot(&state, "shot-b"));
    CHECK(!state.reset_once && state.idle_apply_pending &&
          state.desired_percent == 100);
    uint8_t reset_target = 0;
    bool reset_active = true;
    char reset_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(coffee_pump_strength_target_snapshot(&state, &reset_target,
        &reset_active, reset_shot_id));
    CHECK(reset_target == 100 && !reset_active && state.idle_apply_pending);
    coffee_pump_strength_state_t deferred_startup_state = {};
    coffee_pump_strength_init(&deferred_startup_state);
    CHECK(coffee_pump_strength_select_recipe(&deferred_startup_state,
        "espresso", 1, 60));
    coffee_pump_strength_startup_calibration_update(&deferred_startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    const uint32_t deferred_idle_generation =
        deferred_startup_state.idle_generation;
    CHECK(coffee_pump_strength_override(&deferred_startup_state, 40, nullptr,
                                        deferred_idle_generation) &&
          deferred_startup_state.idle_request_valid &&
          deferred_startup_state.idle_apply_pending &&
          !deferred_startup_state.pending_override &&
          deferred_startup_state.desired_percent == 40);
    const uint32_t pending_idle_generation =
        deferred_startup_state.idle_generation;
    CHECK(coffee_pump_strength_reset(&deferred_startup_state, nullptr,
        pending_idle_generation) &&
        !deferred_startup_state.idle_request_valid &&
        deferred_startup_state.idle_apply_pending &&
        !deferred_startup_state.pending_override &&
        deferred_startup_state.desired_percent == 100);
    CHECK(coffee_pump_strength_begin_shot(&deferred_startup_state,
        "reset-before-start", "espresso", 1, 60));
    CHECK(deferred_startup_state.shot_active &&
          !deferred_startup_state.active_override &&
          !deferred_startup_state.idle_request_valid &&
          deferred_startup_state.desired_percent == 60);

    coffee_pump_strength_state_t startup_state = {};
    coffee_pump_strength_init(&startup_state);
    coffee_pump_strength_worker_available(&startup_state, true, nullptr);
    const uint32_t startup_desired_generation =
        startup_state.desired_generation;
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(startup_state.startup_calibration_valid &&
          startup_state.startup_calibration_frequency_valid &&
          startup_state.startup_calibration_get_valid &&
          startup_state.startup_calibration_get_percent == 0 &&
          startup_state.frequency_valid && startup_state.frequency_hz == 49 &&
          startup_state.calibration_ready &&
          startup_state.desired_generation != startup_desired_generation &&
          startup_state.desired_percent == 100 &&
          startup_state.idle_apply_pending && !startup_state.shot_active);
    CHECK(coffee_pump_strength_begin_shot(&startup_state, "startup-shot",
        "espresso", 2, 75));
    CHECK(startup_state.shot_active && startup_state.frequency_valid &&
          startup_state.frequency_hz == 49 && startup_state.calibration_ready &&
          startup_state.desired_percent == 75 &&
          !startup_state.active_override &&
          !startup_state.idle_request_valid);
    CHECK(coffee_pump_strength_record_set_ack(&startup_state, 75) &&
          startup_state.frequency_valid && startup_state.frequency_hz == 49);
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_VERIFYING, false, 0, false, 0,
        "frequency_no_ack");
    CHECK(!startup_state.startup_calibration_valid &&
          !startup_state.startup_calibration_frequency_valid &&
          !startup_state.frequency_valid && !startup_state.calibration_ready &&
          strcmp(startup_state.startup_calibration_error,
                 "frequency_no_ack") == 0);
    char last_attempt_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES] = {};
    snprintf(last_attempt_error, sizeof(last_attempt_error), "%s",
             "i2c_set_no_ack");
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT, false, 0, false, 0,
        last_attempt_error);
    CHECK(startup_state.startup_calibration_state ==
              COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT &&
          strcmp(startup_state.startup_calibration_error,
                 "i2c_set_no_ack") == 0);
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT, false, 0, false, 0,
        last_attempt_error);
    CHECK(strcmp(startup_state.startup_calibration_error,
                 "i2c_set_no_ack") == 0);
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_PRIMING, false, 0, false, 0, nullptr);
    CHECK(startup_state.startup_calibration_error[0] == '\0');
    return 0;
}
