#ifndef COFFEE_DISPLAY_MODEL_H
#define COFFEE_DISPLAY_MODEL_H

/* Retained display bindings. Python supplies a layout and navigation changes;
 * the native display owner supplies these values at presentation time. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "data_plane.h"

#define COFFEE_DISPLAY_FIELDS(X) \
    X(standby) X(ready_page) X(shot_page) X(brew) X(result) X(history) \
    X(recipes) X(steam) X(cleaning) X(flushing) X(ready) X(common_page) \
    X(common_temperature_accent) X(review_page) X(cold) X(machine_on) \
    X(wifi) X(bluetooth) X(bluetooth_enabled) X(lcc) X(gicar) \
    X(pump_ready) X(pump_fault) X(pressure_ready) X(pressure_fault) \
    X(temperature) X(temperature_three_digits) X(target) X(display_target) \
    X(heater) X(flow) X(flow_reading_valid) X(average_flow_reading_valid) \
    X(pressure) X(pump) X(pump_reading_valid) \
    X(dose) X(output) X(duration) X(recipe_temperature) X(override) \
    X(total_time) X(coffee_time) X(average_flow) X(brew_mode_elapsed) X(temperature_min) \
    X(temperature_max) X(average_heat) X(preheat_time) X(preinfusion_time) X(brewing_time) X(finishing_time) X(index) X(count) \
    X(cleaning_count) X(cleaning_uncertain) X(steam_override) \
    X(steam_active) X(steam_target) X(sensor_temperature) X(pid) \
    X(flow_control) X(flow_active) X(flow_limited) X(flow_fault) \
    X(shot_loading) X(preinfusion_fault) X(bloom) X(preinfusion) \
    X(navigation) X(reading_flow) X(reading_heat) X(flow_state) X(flow_reason) \
    X(brew_reference) X(boiler_target) X(estimated_flow) X(sensor_fresh) X(uptime) X(mode_elapsed) \
    X(display_elapsed) X(min_three_digits) X(max_three_digits) \
    X(pump_color) X(pressure_color) X(bluetooth_color) X(flow_color) X(steam_color) \
    X(profile_stage) X(profile_pump) X(profile_target) X(profile_water) X(profile_goal_g) \
    X(staged) X(yield_g) X(stage_fraction) X(review_details) \
    X(recipe_name) X(timestamp) X(firmware) X(override_label) X(temperature_label) \
    X(flow_label) X(shot_label) X(preinfusion_error) X(steam_label) X(cleaning_label) \
    X(mode_label) X(control_label) X(control_value) X(recipe_footer) X(flow_caption) X(history_position) \
    X(stage_caption) X(objective_reading) X(review_stop) X(flow_readout) \
    X(shot_target) X(shot_warning) X(shot_secondary) X(shot_pump) X(review_hint) X(pump_range) \
    X(thermal_title) X(thermal_reading) X(thermal_warning) X(thermal_override)

typedef enum {
    COFFEE_DISPLAY_FIELD_NONE = 0,
#define COFFEE_DISPLAY_ENUM(name) COFFEE_DISPLAY_FIELD_##name,
    COFFEE_DISPLAY_FIELDS(COFFEE_DISPLAY_ENUM)
#undef COFFEE_DISPLAY_ENUM
    COFFEE_DISPLAY_FIELD_COUNT
} coffee_display_field_t;

static inline unsigned coffee_display_field(const char *name) {
#define COFFEE_DISPLAY_LOOKUP(field) \
    if (strcmp(name, #field) == 0) return COFFEE_DISPLAY_FIELD_##field;
    COFFEE_DISPLAY_FIELDS(COFFEE_DISPLAY_LOOKUP)
#undef COFFEE_DISPLAY_LOOKUP
    return 0;
}

static inline bool coffee_display_value_format(const char *format, bool text) {
    unsigned conversions = 0;
    for (const char *p = format; *p; ++p) {
        if (*p != '%') continue;
        ++p;
        if (*p == '%') continue;
        if (++conversions > 1) return false;
        while (*p == '-' || *p == '+' || *p == ' ' || *p == '0') ++p;
        while (*p >= '0' && *p <= '9') ++p;
        if (*p == '.') {
            ++p;
            while (*p >= '0' && *p <= '9') ++p;
        }
        if (*p != (text ? 's' : 'f')) return false;
    }
    return conversions == 1;
}

enum { COFFEE_DISPLAY_STANDBY, COFFEE_DISPLAY_READY, COFFEE_DISPLAY_BREW,
       COFFEE_DISPLAY_RESULT, COFFEE_DISPLAY_RECIPES, COFFEE_DISPLAY_HISTORY,
       COFFEE_DISPLAY_PLAN, COFFEE_DISPLAY_STATISTICS };

#define COFFEE_DISPLAY_PLAN_ROWS 7

typedef struct {
    char heading[COFFEE_DISPLAY_UI_TEXT_BYTES];
    char rows[COFFEE_DISPLAY_PLAN_ROWS][2][COFFEE_DISPLAY_UI_TEXT_BYTES];
    uint16_t page, count;
    uint8_t row_count;
} coffee_display_plan_t;

typedef struct {
    char today_count[12], today_dose[16];
    char month_count[12], month_dose[16];
    char date_label[16], month_label[16];
    char month_name[10];
    char coverage_note[32];
    char status[32];
    char week_labels[6][6]; // e.g. "25-31"
    uint32_t week_counts[6];
    uint32_t day_counts[31];
    uint8_t day_count, week_count, loaded, today_partial, month_partial;
} coffee_display_statistics_t;

#if defined(__cplusplus)
static_assert(sizeof(coffee_display_statistics_t) <= sizeof(coffee_display_plan_t),
              "statistics display payload must fit the existing plan slot");
#else
_Static_assert(sizeof(coffee_display_statistics_t) <= sizeof(coffee_display_plan_t),
               "statistics display payload must fit the existing plan slot");
#endif

/* Live only. Both clocks are relative to shot execution, before adding
 * the recorded request-to-pump offset. Zero denotes no timed guide. */
typedef struct {
    uint32_t target_ms, exit_ms;
    float value, projected_c;
} coffee_display_goal_t;

typedef struct {
    char recipe_id[COFFEE_SHOT_ID_BYTES];
    uint32_t revision;
    char names[COFFEE_RECIPE_PROFILE_STAGES][COFFEE_DISPLAY_UI_TEXT_BYTES];
} coffee_display_stage_labels_t;

typedef struct {
    double value[COFFEE_DISPLAY_FIELD_COUNT];
    char recipe_name[COFFEE_DISPLAY_UI_TEXT_BYTES];
    char timestamp[COFFEE_DISPLAY_UI_TEXT_BYTES];
    char review_stop[COFFEE_DISPLAY_UI_TEXT_BYTES];
    union {
        coffee_display_goal_t goal;
        coffee_display_plan_t plan;
        coffee_display_statistics_t statistics;
        coffee_display_stage_labels_t stage_labels;
    };
    coffee_display_ui_graph_t graph;
    uint32_t span_ms, observed_ms, bloom_start_ms, bloom_end_ms, pump_start_ms;
    uint64_t dismissed_result_start_us;
    uint8_t graph_mask, view, temperature_state;
    uint8_t stage_entries, stage_count, inspected_stage_plus_one;
    uint32_t stage_end_ms;
    uint32_t stage_start_ms[COFFEE_RECIPE_PROFILE_STAGES];
} coffee_display_frame_t;

// Binding slots are doubles. A scalar shot has no objective code, which
// must remain distinct from an explicit pump-off stage.
static inline int coffee_display_profile_pump(const coffee_display_frame_t *frame) {
    const double pump = frame->value[COFFEE_DISPLAY_FIELD_profile_pump];
    return isfinite(pump) ? (int)pump : -1;
}

static inline bool coffee_display_weight_objective(const coffee_display_frame_t *frame) {
    return coffee_display_profile_pump(frame) == COFFEE_PROFILE_PUMP_TIME ||
        (frame->view == COFFEE_DISPLAY_BREW && !frame->stage_count &&
         frame->value[COFFEE_DISPLAY_FIELD_shot_loading] != 1 &&
         isfinite(frame->value[COFFEE_DISPLAY_FIELD_brewing_time]) &&
         frame->value[COFFEE_DISPLAY_FIELD_output] > 0);
}

typedef struct {
    uint64_t now_us, start_us, request_us, admission_us, end_us, cup_us;
    uint64_t bloom_start_us, bloom_end_us, normal_start_us, tail_end_us;
    uint32_t sample_age_ms;
    uint8_t timer, phase, request_valid, temperature_gap, scale_gap, pressure_gap;
    uint8_t preinfusion_enabled;
    double temperature, target, heater, flow, pressure, pump, weight;
    double inlet, pressure_target;
    bool pressure_commanded;
    double recipe_time, recipe_output, recipe_temperature;
    bool cup_valid, weight_valid;
    char shot_id[COFFEE_SHOT_ID_BYTES];
} coffee_display_observation_t;

typedef struct {
    uint64_t signature;
    uint32_t next;
    coffee_display_ui_command_t command;
    uint8_t field, format_pending;
} coffee_display_cursor_t;

typedef struct {
    uint64_t start_us, end_us;
    bool complete;
} coffee_display_window_t;

typedef struct {
    coffee_display_frame_t frame;
    coffee_shot_recipe_t recipe;
    coffee_display_window_t windows[4];
    uint32_t window_count;
    uint64_t on_since_us, off_since_us, result_since_us, plot_start_us;
    uint64_t brew_mode_start_us, machine_start_us, normal_start_us, last_observed_us;
    uint64_t cup_us;
    double weight;
    bool weight_valid, preinfusion_enabled;
    uint32_t trace_revision;
    bool observed, off_duration_known, machine_on, cold, ready;
    char shot_id[COFFEE_SHOT_ID_BYTES];
} coffee_display_model_t;

/* Cumulative counters and 5 ms buckets, differenced by profile_runtime.py. */
typedef struct {
    uint64_t at_us, cycles, presentations, prepare_us, push_us;
    uint32_t cycle_intervals[64], present_intervals[64], prepare_times[64], push_times[64];
} coffee_display_profile_t;

static inline void coffee_display_graph_clear_bin(coffee_display_ui_graph_t *g,
                                                   unsigned i) {
    g->trace[i * 4] = 254;
    g->trace[i * 4 + 1] = 255;
    g->trace[i * 4 + 2] = g->trace[i * 4 + 3] = 254;
    g->pump_trace[i] = g->pressure_trace[i] = g->weight_trace[i] = 254;
    g->inlet_trace[i] = g->target_pressure_trace[i] = 254;
}

static inline void coffee_display_graph_clear(coffee_display_ui_graph_t *g) {
    for (unsigned i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i)
        coffee_display_graph_clear_bin(g, i);
}

static inline void coffee_display_model_init(coffee_display_model_t *m) {
    memset(m, 0, sizeof(*m));
    m->cold = true;
    m->frame.graph_mask = 31;
    for (unsigned i = 0; i < COFFEE_DISPLAY_FIELD_COUNT; ++i)
        m->frame.value[i] = NAN;
    coffee_display_graph_clear(&m->frame.graph);
}

static inline uint32_t coffee_display_elapsed_ms(uint64_t at, uint64_t start) {
    return start && at >= start ? (uint32_t)((at - start) / 1000) : 0;
}

static inline bool coffee_display_temperature_three_digits(double temperature) {
    return isfinite(temperature) && temperature >= 100.0;
}

#ifdef __cplusplus
extern "C" {
#endif
int coffee_display_link(coffee_display_ui_command_t *commands, size_t count);
bool coffee_display_validate(const coffee_display_ui_command_t *commands, size_t count,
    uint16_t width, uint16_t height, bool has_graph);
bool coffee_display_shot_observation(coffee_display_observation_t *observation,
    const coffee_brew_request_snapshot_t *request, const coffee_shot_live_summary_t *shot);
void coffee_display_update(coffee_display_model_t *model,
    const coffee_display_observation_t *observation, const coffee_shot_live_summary_t *shot);
#ifndef ESP_PLATFORM
void coffee_display_model_shot_review(coffee_display_model_t *, const coffee_shot_live_summary_t *);
void coffee_display_model_observe(coffee_display_model_t *, const coffee_display_observation_t *);
void coffee_display_graph_extend(coffee_display_frame_t *, uint32_t);
#endif
bool coffee_data_plane_display_model(coffee_display_model_t *model);
void coffee_data_plane_display_context(const coffee_display_frame_t *frame);
void coffee_data_plane_display_profile(coffee_display_profile_t *profile);
#ifdef __cplusplus
}
#endif
#endif
