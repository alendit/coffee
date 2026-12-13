#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "display_model.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "check failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return false; \
    } \
} while (0)

static coffee_display_observation_t observation(uint64_t now_us,
                                                 uint8_t timer) {
    coffee_display_observation_t value = {0};
    value.now_us = now_us;
    value.sample_age_ms = 0;
    value.timer = timer;
    value.phase = COFFEE_SHOT_LIVE_IDLE;
    value.temperature = 93.0;
    value.target = 94.0;
    value.heater = 50.0;
    value.flow = 1.0;
    value.pressure = 8.0;
    value.pump = 50.0;
    value.recipe_time = 30.0;
    value.recipe_output = 36.0;
    value.recipe_temperature = 94.0;
    return value;
}

static void shot_id(coffee_display_observation_t *value, const char *id) {
    strncpy(value->shot_id, id, sizeof(value->shot_id) - 1);
}

static uint16_t temperature_at(const coffee_display_ui_graph_t *graph,
                               unsigned bin) {
    unsigned offset = bin * 4;
    return (uint16_t)graph->trace[offset] |
           (uint16_t)graph->trace[offset + 1] << 8;
}

static bool test_long_shot_merges_bins_without_reusing_old_samples(void) {
    coffee_display_frame_t frame = {0};
    frame.span_ms = 40000;
    coffee_display_ui_graph_t *g = &frame.graph;
    coffee_display_graph_clear(g);
    // At double the span, 0/1 and 2/3 collide, and 75 is the last source.
    g->weight_trace[0] = 255;
    g->weight_trace[1] = 12;
    g->pump_trace[2] = 48;
    g->pump_trace[3] = 0;
    g->pressure_trace[2] = 80;
    g->pressure_trace[3] = 255;
    g->target_pressure_trace[3] = 92;
    g->inlet_trace[75] = 24;
    g->trace[75 * 4] = 0xa2;
    g->trace[75 * 4 + 1] = 3;
    coffee_display_graph_extend(&frame, 80000);
    CHECK(frame.span_ms == 80000 && g->weight_trace[0] == 255);
    CHECK(g->pump_trace[1] == 0 && g->pressure_trace[1] == 255);
    CHECK(g->target_pressure_trace[1] == 92 && g->inlet_trace[37] == 24);
    CHECK(temperature_at(g, 37) == 930 && temperature_at(g, 75) == 0xfffe);
    CHECK(g->inlet_trace[75] == 254 && g->weight_trace[1] == 254);
    CHECK(g->pump_trace[2] == 254 && g->target_pressure_trace[3] == 254);
    return true;
}

static bool test_idle_status_tracks_temperature_and_target(void) {
    CHECK(!coffee_display_temperature_three_digits(99.9));
    CHECK(coffee_display_temperature_three_digits(100.0));
    CHECK(coffee_display_temperature_three_digits(137.2));
    CHECK(!coffee_display_temperature_three_digits(NAN));

    coffee_display_model_t model;
    coffee_display_model_init(&model);

    coffee_display_observation_t value = observation(
        1000000, COFFEE_MACHINE_TIMER_OFF);
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_STANDBY);

    const uint64_t on_since_us = 2000000;
    value = observation(on_since_us, COFFEE_MACHINE_TIMER_READY);
    value.temperature = 92.0;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_READY);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_cold] == 1.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_ready] == 1.0);

    value.now_us += 30ULL * 60ULL * 1000000ULL;
    value.temperature = 91.9;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.temperature_state == COFFEE_MACHINE_TIMER_WARMING);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_ready] == 0.0);
    value.timer = COFFEE_MACHINE_TIMER_LAST_SHOT;
    value.temperature = 96.1;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.temperature_state == COFFEE_MACHINE_TIMER_COOLING);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_ready] == 0.0);
    value.temperature = 96.0;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_ready] == 1.0);
    value.target = 99.0;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.temperature_state == COFFEE_MACHINE_TIMER_WARMING);
    value.sample_age_ms = 5001;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_STANDBY);
    CHECK(model.frame.temperature_state == COFFEE_MACHINE_TIMER_OFF);
    value = observation(value.now_us + 10ULL * 60ULL * 1000000ULL,
                        COFFEE_MACHINE_TIMER_READY);
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_cold] == 0.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_ready] == 1.0);
    value.temperature = NAN;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_ready] == 0.0);
    CHECK(model.frame.temperature_state == COFFEE_MACHINE_TIMER_OFF);
    return true;
}

static bool test_phase_durations_follow_transitions_and_freeze(void) {
    coffee_display_model_t model;
    coffee_display_model_init(&model);
    coffee_display_observation_t value = observation(11300000, COFFEE_MACHINE_TIMER_READY);
    value.request_valid = 1;
    value.request_us = 2000000;
    value.preinfusion_enabled = true;
    shot_id(&value, "phases");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_READY);
    CHECK(isnan(model.frame.value[COFFEE_DISPLAY_FIELD_preinfusion_time]));
    CHECK(isnan(model.frame.value[COFFEE_DISPLAY_FIELD_brewing_time]));

    value.now_us = 16600000;
    value.start_us = 14300000;
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_preheat_time] == 12.3);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_preinfusion_time] == 2.3);
    CHECK(isnan(model.frame.value[COFFEE_DISPLAY_FIELD_brewing_time]));

    value.now_us = 29800000;
    value.normal_start_us = 17500000;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_preheat_time] == 12.3);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_preinfusion_time] == 3.2);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brewing_time] == 12.3);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brew_mode_elapsed] == 15.5);

    value.now_us = 31000000;
    value.end_us = 29900000; // End falls between display observations.
    value.request_valid = 0;
    value.phase = COFFEE_SHOT_LIVE_TAIL;
    value.timer = COFFEE_MACHINE_TIMER_LAST_SHOT;
    value.heater = 0.0;
    value.flow = 0.0;
    value.pump = 0.0;
    value.pressure = 0.0;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_BREW);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brewing_time] == 12.4);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_finishing_time] == 1.1);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_total_time] == 15.6);
    CHECK(model.frame.observed_ms == 29000);
    const unsigned finishing_bin = model.frame.observed_ms * 75 / model.frame.span_ms;
    const uint8_t *finishing_trace = model.frame.graph.trace + finishing_bin * 4;
    CHECK(temperature_at(&model.frame.graph, finishing_bin) == 930);
    CHECK(finishing_trace[2] == 0 && finishing_trace[3] == 0);
    CHECK(model.frame.graph.pump_trace[finishing_bin] == 0 &&
          model.frame.graph.pressure_trace[finishing_bin] == 0);

    value.now_us = 32000000;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brewing_time] == 12.4);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_finishing_time] == 2.1);
    value.phase = COFFEE_SHOT_LIVE_IDLE;
    value.tail_end_us = 32500000;
    value.now_us = 33000000;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_RESULT);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_preheat_time] == 12.3);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_preinfusion_time] == 3.2);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brewing_time] == 12.4);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_finishing_time] == 2.6);
    CHECK(model.frame.observed_ms == 30500);
    coffee_brew_request_snapshot_t request = {0};
    coffee_shot_live_summary_t completed = {0};
    completed.completed.available = 1;
    strcpy(completed.completed.shot_id, "phases");
    completed.completed.machine_end_us = value.end_us;
    completed.completed.tail_end_us = value.tail_end_us;
    coffee_display_observation_t translated = {0};
    translated.now_us = value.now_us;
    CHECK(coffee_display_shot_observation(&translated, &request, &completed));
    CHECK(translated.phase == COFFEE_SHOT_LIVE_IDLE &&
          translated.end_us == value.end_us &&
          translated.tail_end_us == value.tail_end_us &&
          strcmp(translated.shot_id, "phases") == 0);
    value.now_us += 10000000;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_finishing_time] == 2.6);

    // A recipe without preinfusion goes directly from preheat to brewing.
    value = observation(50000000, COFFEE_MACHINE_TIMER_SHOT);
    value.request_us = 45000000;
    value.start_us = 47000000;
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    shot_id(&value, "no-preinfusion");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_preheat_time] == 2.0);
    CHECK(isnan(model.frame.value[COFFEE_DISPLAY_FIELD_preinfusion_time]));
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brewing_time] == 3.0);
    return true;
}

static bool test_request_admission_trace_horizon_and_gaps(void) {
    coffee_display_model_t model;
    coffee_display_model_init(&model);
    coffee_display_observation_t value = observation(
        1000000, COFFEE_MACHINE_TIMER_WARMING);
    coffee_display_model_observe(&model, &value);

    value = observation(3000000, COFFEE_MACHINE_TIMER_READY);
    value.request_valid = 1;
    value.request_us = 2000000;
    shot_id(&value, "shot-live");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_READY);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 0.0);

    value = observation(8000000, COFFEE_MACHINE_TIMER_SHOT);
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    value.start_us = 6000000;
    value.request_us = 2000000;
    value.temperature = 92.5;
    value.heater = 50.0;
    value.flow = 1.24;
    value.pressure = 8.4;
    value.pump = 55.0;
    shot_id(&value, "shot-live");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_BREW);
    CHECK(model.plot_start_us == 2000000);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 0.0);
    CHECK(model.frame.pump_start_ms == 4000U);
    CHECK(model.frame.span_ms == 45000U);
    CHECK(temperature_at(&model.frame.graph, 10) == 925U);
    CHECK(model.frame.graph.trace[10 * 4 + 2] == 50U);
    CHECK(model.frame.graph.trace[10 * 4 + 3] == 124U);
    CHECK(model.frame.graph.pump_trace[10] == 55U);
    CHECK(model.frame.graph.pressure_trace[10] == 84U);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_temperature] == 92.5);

    value = observation(9000000, COFFEE_MACHINE_TIMER_SHOT);
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    value.start_us = 6000000;
    value.request_us = 2000000;
    value.temperature = NAN;
    value.temperature_gap = 1;
    value.heater = 60.0;
    value.flow = NAN;
    value.scale_gap = 1;
    value.pressure = NAN;
    value.pressure_gap = 1;
    value.pump = 60.0;
    shot_id(&value, "shot-live");
    coffee_display_model_observe(&model, &value);
    CHECK(temperature_at(&model.frame.graph, 11) == 0xffffU);
    CHECK(model.frame.graph.trace[11 * 4 + 2] == 60U);
    CHECK(model.frame.graph.trace[11 * 4 + 3] == 255U);
    CHECK(model.frame.graph.pump_trace[11] == 60U);
    CHECK(model.frame.graph.pressure_trace[11] == 255U);

    value = observation(20000000, COFFEE_MACHINE_TIMER_SHOT);
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    value.start_us = 6000000;
    value.request_us = 2000000;
    value.preinfusion_enabled = true;
    value.normal_start_us = 16000000;
    value.temperature = 94.25;
    value.heater = 65.0;
    value.flow = 1.5;
    value.pressure = 9.0;
    value.pump = 70.0;
    shot_id(&value, "shot-live");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_temperature] == 94.25);

    bool kept_sample = false;
    bool kept_gap = false;
    for (unsigned bin = 0; bin < COFFEE_DISPLAY_UI_GRAPH_BINS; ++bin) {
        if (temperature_at(&model.frame.graph, bin) == 925U &&
            model.frame.graph.trace[bin * 4 + 2] == 50U &&
            model.frame.graph.trace[bin * 4 + 3] == 124U) kept_sample = true;
        if (temperature_at(&model.frame.graph, bin) == 0xffffU &&
            model.frame.graph.trace[bin * 4 + 2] == 60U &&
            model.frame.graph.trace[bin * 4 + 3] == 255U) kept_gap = true;
    }
    CHECK(kept_sample);
    CHECK(kept_gap);
    CHECK(model.frame.span_ms == 55000U);
    return true;
}

static bool test_short_shot_frozen_result_and_expiration(void) {
    coffee_display_model_t model;
    coffee_display_model_init(&model);
    coffee_display_observation_t value = observation(
        1000000, COFFEE_MACHINE_TIMER_WARMING);
    coffee_display_model_observe(&model, &value);

    value = observation(2000000, COFFEE_MACHINE_TIMER_SHOT);
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    value.start_us = 2000000;
    shot_id(&value, "short-shot");
    coffee_display_model_observe(&model, &value);
    value = observation(6999000, COFFEE_MACHINE_TIMER_LAST_SHOT);
    value.phase = COFFEE_SHOT_LIVE_TAIL;
    value.start_us = 2000000;
    value.end_us = 6999000;
    shot_id(&value, "short-shot");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_BREW);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_finishing_time] == 0.0);
    value.now_us = 7500000;
    value.phase = COFFEE_SHOT_LIVE_IDLE;
    value.tail_end_us = value.now_us;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_READY);

    const uint64_t long_start_us = 8000000;
    value = observation(long_start_us, COFFEE_MACHINE_TIMER_SHOT);
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    value.start_us = long_start_us;
    shot_id(&value, "long-shot");
    coffee_display_model_observe(&model, &value);
    value = observation(long_start_us + 2000000ULL,
                        COFFEE_MACHINE_TIMER_SHOT);
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    value.start_us = long_start_us;
    value.cup_valid = true;
    value.cup_us = long_start_us + 1000000ULL;
    value.weight_valid = true;
    value.weight = 36.0;
    value.temperature = 95.0;
    shot_id(&value, "long-shot");
    coffee_display_model_observe(&model, &value);

    const uint64_t result_us = long_start_us + 5000000ULL;
    value = observation(result_us, COFFEE_MACHINE_TIMER_LAST_SHOT);
    value.phase = COFFEE_SHOT_LIVE_TAIL;
    value.start_us = long_start_us;
    value.end_us = result_us;
    value.cup_valid = true;
    value.cup_us = long_start_us + 1000000ULL;
    value.weight_valid = true;
    value.weight = 99.0; /* A tail sample must not enter the machine-end result. */
    shot_id(&value, "long-shot");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_BREW);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_total_time] == 5.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_coffee_time] == 4.0);
    CHECK(fabs(model.frame.value[COFFEE_DISPLAY_FIELD_average_flow] - 9.0) < 0.001);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_finishing_time] == 0.0);

    const uint64_t close_us = result_us + 1000000ULL;
    value = observation(close_us, COFFEE_MACHINE_TIMER_LAST_SHOT);
    value.phase = COFFEE_SHOT_LIVE_IDLE;
    value.start_us = long_start_us;
    value.end_us = result_us;
    value.tail_end_us = close_us;
    value.cup_valid = true;
    value.cup_us = long_start_us + 1000000ULL;
    value.weight_valid = true;
    value.weight = 99.0;
    shot_id(&value, "long-shot");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_RESULT);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_finishing_time] == 1.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_total_time] == 5.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_coffee_time] == 4.0);
    CHECK(fabs(model.frame.value[COFFEE_DISPLAY_FIELD_average_flow] - 9.0) < 0.001);

    coffee_shot_live_summary_t completed = {0};
    completed.completed.available = 1;
    strcpy(completed.completed.shot_id, "long-shot");
    completed.completed.review.temperature_intervals = 2;
    completed.completed.review.temperature_min_c = 93;
    completed.completed.review.temperature_max_c = 95;
    completed.completed.review.heater_observations = 4;
    completed.completed.review.heat_sum = 125;
    coffee_display_model_shot_review(&model, &completed);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_temperature_min] == 93);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_temperature_max] == 95);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_average_heat] == 31.25);

    coffee_display_ui_graph_t frozen_graph = model.frame.graph;
    value = observation(close_us + 30000000ULL,
                        COFFEE_MACHINE_TIMER_LAST_SHOT);
    value.temperature = 75.0;
    value.weight_valid = true;
    value.weight = 99.0;
    shot_id(&value, "long-shot");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_RESULT);
    CHECK(memcmp(&model.frame.graph, &frozen_graph, sizeof(frozen_graph)) == 0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_temperature] == 75.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_temperature_min] == 93);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_temperature_max] == 95);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_average_heat] == 31.25);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_total_time] == 5.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_coffee_time] == 4.0);
    CHECK(fabs(model.frame.value[COFFEE_DISPLAY_FIELD_average_flow] - 9.0) < 0.001);

    value.now_us = close_us + 60000000ULL - 1ULL;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_RESULT);
    value.now_us += 1ULL;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_READY);
    return true;
}

static bool test_brew_mode_elapsed_starts_at_admission(void) {
    coffee_display_model_t model;
    coffee_display_model_init(&model);
    coffee_display_observation_t value = observation(
        500000, COFFEE_MACHINE_TIMER_WARMING);
    coffee_display_model_observe(&model, &value);

    value = observation(3000000, COFFEE_MACHINE_TIMER_READY);
    value.request_valid = 1;
    value.request_us = 2000000;
    shot_id(&value, "mode-timer");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_READY);
    CHECK(isnan(model.frame.value[COFFEE_DISPLAY_FIELD_brew_mode_elapsed]));

    value.admission_us = 3100000;
    value.now_us = 3200000;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_BREW);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 1.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brew_mode_elapsed] == .1);
    CHECK(model.window_count == 0);

    value = observation(8000000, COFFEE_MACHINE_TIMER_SHOT);
    value.request_valid = 1;
    value.request_us = 2000000;
    value.admission_us = 3100000;
    value.phase = COFFEE_SHOT_LIVE_MACHINE;
    value.start_us = 6000000;
    value.cup_valid = true;
    value.cup_us = 7000000;
    shot_id(&value, "mode-timer");
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brew_mode_elapsed] == 4.9);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 0.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_total_time] == 2.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_coffee_time] == 1.0);

    value.now_us = 9000000;
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_brew_mode_elapsed] == 5.9);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_total_time] == 3.0);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_coffee_time] == 2.0);
    return true;
}

static bool test_new_request_does_not_inherit_previous_tail(void) {
    coffee_display_model_t model;
    coffee_display_model_init(&model);
    coffee_display_observation_t value = observation(5000000, COFFEE_MACHINE_TIMER_LAST_SHOT);
    coffee_brew_request_snapshot_t request = {0};
    request.valid = 1;
    request.requested_us = 4000000;
    strcpy(request.shot_id, "next-shot");
    coffee_shot_live_summary_t live = {0};
    live.phase = COFFEE_SHOT_LIVE_TAIL;
    strcpy(live.shot_id, "previous-shot");
    live.start_monotonic_us = 1000000;
    live.has_machine_end = 1;
    live.machine_end_us = 3000000;
    live.has_last_weight_delta = live.scale_eligible = 1;
    live.last_weight_delta_cg = 9999;
    CHECK(!coffee_display_shot_observation(&value, &request, &live));
    coffee_display_model_observe(&model, &value);
    live.review.temperature_intervals = 1;
    live.review.temperature_min_c = live.review.temperature_max_c = 149;
    coffee_display_model_shot_review(&model, &live);
    CHECK(isnan(model.frame.value[COFFEE_DISPLAY_FIELD_temperature_min]));
    CHECK(model.frame.view == COFFEE_DISPLAY_READY);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 0);
    CHECK(model.machine_start_us == 0 && !model.weight_valid);
    live.phase = COFFEE_SHOT_LIVE_MACHINE;
    strcpy(live.shot_id, request.shot_id);
    live.start_monotonic_us = 5000000;
    live.has_machine_end = live.has_last_weight_delta = 0;
    value.now_us = 5200000;
    value.timer = COFFEE_MACHINE_TIMER_SHOT;
    CHECK(coffee_display_shot_observation(&value, &request, &live));
    coffee_display_model_observe(&model, &value);
    CHECK(model.frame.view == COFFEE_DISPLAY_BREW);
    CHECK(model.plot_start_us == request.requested_us);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 0);
    CHECK(model.frame.pump_start_ms == 1000);
    CHECK(model.frame.value[COFFEE_DISPLAY_FIELD_total_time] == .2);
    return true;
}

int main(void) {
    bool passed = true;
    passed = test_long_shot_merges_bins_without_reusing_old_samples() && passed;
    passed = test_idle_status_tracks_temperature_and_target() && passed;
    passed = test_request_admission_trace_horizon_and_gaps() && passed;
    passed = test_brew_mode_elapsed_starts_at_admission() && passed;
    passed = test_short_shot_frozen_result_and_expiration() && passed;
    passed = test_phase_durations_follow_transitions_and_freeze() && passed;
    passed = test_new_request_does_not_inherit_previous_tail() && passed;
    if (!passed) return 1;
    puts("native display model witness: ok");
    return 0;
}
