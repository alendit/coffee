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
    double value[COFFEE_DISPLAY_FIELD_COUNT];
    char recipe_name[COFFEE_DISPLAY_UI_TEXT_BYTES];
    char timestamp[COFFEE_DISPLAY_UI_TEXT_BYTES];
    char review_stop[COFFEE_DISPLAY_UI_TEXT_BYTES];
    union {
        coffee_display_goal_t goal;
        coffee_display_plan_t plan;
        coffee_display_statistics_t statistics;
        struct {
            char recipe_id[COFFEE_SHOT_ID_BYTES];
            uint32_t revision;
            char names[COFFEE_RECIPE_PROFILE_STAGES][COFFEE_DISPLAY_UI_TEXT_BYTES];
        } stage_labels;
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

static inline bool coffee_display_shot_matches_request(
    const coffee_brew_request_snapshot_t *request, const coffee_shot_live_summary_t *shot) {
    return !request->valid ||
        (shot->phase != COFFEE_SHOT_LIVE_IDLE &&
         strcmp(request->shot_id, shot->shot_id) == 0 &&
         shot->start_monotonic_us >= request->requested_us);
}

static inline bool coffee_display_shot_observation(coffee_display_observation_t *o,
    const coffee_brew_request_snapshot_t *request, const coffee_shot_live_summary_t *shot) {
    const bool matches_live = coffee_display_shot_matches_request(request, shot);
    const bool matches_completed = shot->completed.available &&
        (!request->valid ||
         (strcmp(request->shot_id, shot->completed.shot_id) == 0 &&
          request->requested_us <= shot->completed.machine_end_us));
    const bool matches = matches_live || matches_completed;
    o->request_valid = request->valid;
    o->request_us = request->requested_us;
    o->admission_us = request->valid ? request->admission_us : 0;
    o->phase = matches_live ? shot->phase : (uint8_t)COFFEE_SHOT_LIVE_IDLE;
    const char *shot_id = request->valid ? request->shot_id :
        shot->phase != COFFEE_SHOT_LIVE_IDLE ? shot->shot_id :
        matches_completed ? shot->completed.shot_id : shot->shot_id;
    memcpy(o->shot_id, shot_id, sizeof(o->shot_id));
    o->start_us = matches_live && shot->phase != COFFEE_SHOT_LIVE_IDLE ?
        shot->start_monotonic_us : 0;
    o->end_us = matches_live && shot->has_machine_end ?
        shot->machine_end_us : matches_completed ?
            shot->completed.machine_end_us : 0;
    o->tail_end_us = matches_completed ? shot->completed.tail_end_us : 0;
    o->cup_us = matches ? shot->cup_onset_us : 0;
    o->cup_valid = matches && shot->has_cup_onset && shot->cup_onset_us >= shot->start_monotonic_us && shot->cup_onset_us <= o->now_us;
    o->weight_valid = matches && shot->has_last_weight_delta && shot->scale_eligible && shot->scale_quality_flags == 0 && shot->last_weight_delta_cg >= 0;
    o->weight = shot->last_weight_delta_cg / 100.0;
    const coffee_shot_preinfusion_t *preinfusion =
        matches_live && shot->phase != COFFEE_SHOT_LIVE_IDLE ?
        &shot->preinfusion : matches_completed ?
            &shot->completed.preinfusion : NULL;
    o->bloom_start_us = preinfusion != NULL &&
        preinfusion->has_bloom_start_us ? preinfusion->bloom_start_us : 0;
    o->bloom_end_us = preinfusion != NULL &&
        preinfusion->has_bloom_end_us ? preinfusion->bloom_end_us : 0;
    o->normal_start_us = preinfusion != NULL &&
        preinfusion->has_normal_brew_start_us ?
            preinfusion->normal_brew_start_us : 0;
    return matches;
}

typedef struct {
    coffee_display_frame_t frame;
    coffee_shot_recipe_t recipe;
    struct { uint64_t start_us, end_us; bool complete; } windows[4];
    unsigned window_count;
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

static inline void coffee_display_model_shot_review(coffee_display_model_t *m,
    const coffee_shot_live_summary_t *shot) {
    const coffee_shot_review_stats_t *stats = NULL;
    if (shot->phase != COFFEE_SHOT_LIVE_IDLE && strcmp(m->shot_id, shot->shot_id) == 0)
        stats = &shot->review;
    else if (shot->completed.available && strcmp(m->shot_id, shot->completed.shot_id) == 0)
        stats = &shot->completed.review;
    if (!stats) return;
    m->frame.value[COFFEE_DISPLAY_FIELD_temperature_min] =
        stats->temperature_intervals ? stats->temperature_min_c : NAN;
    m->frame.value[COFFEE_DISPLAY_FIELD_temperature_max] =
        stats->temperature_intervals ? stats->temperature_max_c : NAN;
    m->frame.value[COFFEE_DISPLAY_FIELD_average_heat] = stats->heater_observations ?
        stats->heat_sum / stats->heater_observations : NAN;
}

/* Expand in whole seconds and rebin observed samples, preserving explicit
 * channel gaps. The graph remains bounded as a long shot extends its horizon. */
static inline void coffee_display_graph_extend(coffee_display_frame_t *f,
                                               uint32_t span) {
    if (span <= f->span_ms) return;
    // The span only grows. Bin zero stays put and every other bin moves
    // strictly left. Consume in order so no graph copy lives on the task stack.
    coffee_display_ui_graph_t *g = &f->graph;
    for (unsigned i = 1; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i) {
        unsigned dst = (unsigned)((uint64_t)i * f->span_ms / span);
        const uint8_t *source = g->trace + i * 4;
        uint8_t *target = g->trace + dst * 4;
        if ((source[0] != 254 || source[1] != 255) &&
            !(target[0] == 255 && target[1] == 255)) {
            target[0] = source[0]; target[1] = source[1];
        }
        if (source[2] != 254 && target[2] != 255) target[2] = source[2];
        if (source[3] != 254 && target[3] != 255) target[3] = source[3];
        if (g->pump_trace[i] != 254) g->pump_trace[dst] = g->pump_trace[i];
        if (g->weight_trace[i] != 254 && g->weight_trace[dst] != 255)
            g->weight_trace[dst] = g->weight_trace[i];
        if (g->inlet_trace[i] != 254 && g->inlet_trace[dst] != 255)
            g->inlet_trace[dst] = g->inlet_trace[i];
        if (g->target_pressure_trace[i] != 254)
            g->target_pressure_trace[dst] = g->target_pressure_trace[i];
        if (g->pressure_trace[i] != 254 && g->pressure_trace[dst] != 255)
            g->pressure_trace[dst] = g->pressure_trace[i];
        coffee_display_graph_clear_bin(g, i);
    }
    f->span_ms = span;
}

static inline uint32_t coffee_display_trace_span(const coffee_display_observation_t *o,
                                                 uint32_t observed_ms) {
    double target = isfinite(o->recipe_time) && o->recipe_time > 0 ? o->recipe_time : 30;
    double origin = o->preinfusion_enabled && o->normal_start_us >= o->start_us && o->start_us ?
        (o->normal_start_us - o->start_us) / 1000000.0 : 0;
    double pump_offset = o->request_us && o->start_us >= o->request_us ?
        (o->start_us - o->request_us) / 1000000.0 : 0;
    double required = fmax(40, fmax(fmin(600, target) + origin + 10,
        fmax(0, observed_ms / 1000.0 - pump_offset)));
    return (uint32_t)(ceil((ceil(required / 5) * 5 + pump_offset) / 5) * 5000);
}

static inline void coffee_display_model_phases(coffee_display_model_t *m,
    uint64_t machine_end_us, uint64_t tail_end_us, bool has_tail) {
    double *v = m->frame.value;
    const uint64_t pump = m->machine_start_us;
    const uint64_t brew = m->preinfusion_enabled ? m->normal_start_us : pump;
    v[COFFEE_DISPLAY_FIELD_preheat_time] =
        coffee_display_elapsed_ms(pump ? pump : machine_end_us,
            m->plot_start_us) / 1000.0;
    v[COFFEE_DISPLAY_FIELD_preinfusion_time] = pump && m->preinfusion_enabled ?
        coffee_display_elapsed_ms(brew ? brew : machine_end_us, pump) / 1000.0 : NAN;
    v[COFFEE_DISPLAY_FIELD_brewing_time] = brew ?
        coffee_display_elapsed_ms(machine_end_us, brew) / 1000.0 : NAN;
    v[COFFEE_DISPLAY_FIELD_finishing_time] = has_tail &&
        tail_end_us >= machine_end_us ?
            coffee_display_elapsed_ms(tail_end_us, machine_end_us) / 1000.0 : NAN;
}

static inline void coffee_display_model_observe(coffee_display_model_t *m,
    const coffee_display_observation_t *o) {
    coffee_display_frame_t *f = &m->frame;
    const bool on = o->sample_age_ms <= 5000 && o->timer != 0;
    const bool pending = o->request_valid && o->start_us == 0;
    const bool loading = pending && o->admission_us != 0;
    const bool active = loading || (!pending && (o->phase == COFFEE_SHOT_LIVE_MACHINE ||
        o->phase == COFFEE_SHOT_LIVE_TAIL ||
        o->timer == COFFEE_MACHINE_TIMER_SHOT));
    // An unconfirmed stock timer returned to idle without a shot or stop.
    // Withdraw its provisional window before resolving any prior completion.
    if (on && !active && f->view == COFFEE_DISPLAY_BREW && !m->shot_id[0] &&
        o->timer != COFFEE_MACHINE_TIMER_LAST_SHOT) {
        if (m->window_count && m->windows[m->window_count - 1].start_us == m->machine_start_us)
            --m->window_count;
        f->view = COFFEE_DISPLAY_READY;
    }
    const uint64_t start = o->start_us;
    if (on && active && start && (m->window_count == 0 ||
        m->windows[m->window_count - 1].start_us != start)) {
        if (m->window_count == 4) {
            memmove(m->windows, m->windows + 1, 3 * sizeof(m->windows[0]));
            --m->window_count;
        }
        m->windows[m->window_count].start_us = start;
        m->windows[m->window_count].end_us = 0;
        m->windows[m->window_count].complete = false;
        ++m->window_count;
    }
    if (m->window_count && !m->windows[m->window_count - 1].end_us &&
        (!on || !active || !start)) {
        m->windows[m->window_count - 1].end_us = o->tail_end_us ?
            o->tail_end_us : o->end_us ? o->end_us : o->now_us;
        m->windows[m->window_count - 1].complete = on;
    }
    while (m->window_count && m->windows[0].end_us && o->now_us > m->windows[0].end_us + 60000000) {
        memmove(m->windows, m->windows + 1, (--m->window_count) * sizeof(m->windows[0]));
    }
    if (!m->observed) {
        m->observed = true;
        m->off_since_us = on ? 0 : o->now_us;
    }
    if (!on) {
        if (m->machine_on) {
            m->off_since_us = o->now_us;
            m->off_duration_known = true;
        }
        f->view = COFFEE_DISPLAY_STANDBY;
        m->result_since_us = 0;
    } else {
        if (!m->machine_on) {
            m->cold = !m->off_duration_known ||
                o->now_us - m->off_since_us > 3600000000ULL;
            m->on_since_us = o->now_us;
            f->view = COFFEE_DISPLAY_READY;
        }
        if (active) {
            if (f->view != COFFEE_DISPLAY_BREW ||
                (o->shot_id[0] && m->shot_id[0] &&
                 strcmp(m->shot_id, o->shot_id) != 0)) {
                coffee_display_graph_clear(&f->graph);
                m->plot_start_us = o->request_us ? o->request_us :
                    o->start_us ? o->start_us : o->now_us;
                m->brew_mode_start_us = o->admission_us ? o->admission_us : o->start_us;
                m->machine_start_us = o->start_us;
                m->normal_start_us = 0;
                m->preinfusion_enabled = o->preinfusion_enabled;
                m->cup_us = 0;
                m->weight_valid = false;
                f->span_ms = coffee_display_trace_span(o, 0);
                f->observed_ms = 0;
                m->result_since_us = 0;
                f->value[COFFEE_DISPLAY_FIELD_coffee_time] = NAN;
                f->value[COFFEE_DISPLAY_FIELD_average_flow] = NAN;
                f->value[COFFEE_DISPLAY_FIELD_temperature_min] = NAN;
                f->value[COFFEE_DISPLAY_FIELD_temperature_max] = NAN;
                f->value[COFFEE_DISPLAY_FIELD_average_heat] = NAN;
                memcpy(m->shot_id, o->shot_id, sizeof(m->shot_id));
            }
            if (o->start_us) m->machine_start_us = o->start_us;
            if (o->normal_start_us) m->normal_start_us = o->normal_start_us;
            m->cup_us = o->cup_valid ? o->cup_us : 0;
            if (o->phase != COFFEE_SHOT_LIVE_TAIL) {
                m->weight = o->weight;
                m->weight_valid = o->weight_valid;
            }
            if (!m->shot_id[0]) memcpy(m->shot_id, o->shot_id, sizeof(m->shot_id));
            f->view = COFFEE_DISPLAY_BREW;
            f->observed_ms = coffee_display_elapsed_ms(o->now_us, m->plot_start_us);
            coffee_display_graph_extend(f, coffee_display_trace_span(o, f->observed_ms));
            unsigned bin = f->span_ms ? (unsigned)((uint64_t)f->observed_ms * 75 / f->span_ms) : 0;
            if (bin > 75) bin = 75;
            f->graph.target_pressure_trace[bin] = o->pressure_commanded &&
                isfinite(o->pressure_target) && o->pressure_target >= 0 && o->pressure_target <= 16 ?
                (uint8_t)(o->pressure_target * 10 + .5) : 255;
            if (f->graph.inlet_trace[bin] != 255)
                f->graph.inlet_trace[bin] = isfinite(o->inlet) && o->inlet >= 0 && o->inlet <= 25.3 ?
                    (uint8_t)(o->inlet * 10 + .5) : 255;
            if (f->graph.weight_trace[bin] != 255)
                f->graph.weight_trace[bin] = o->weight_valid && o->weight <= 126.5 ?
                    (uint8_t)(o->weight * 2 + .5) : 255;
            uint8_t *slot = f->graph.trace + bin * 4;
            if (isfinite(o->temperature) && !o->temperature_gap &&
                !(slot[0] == 255 && slot[1] == 255)) {
                unsigned temp = (unsigned)(fmax(0, fmin(150, o->temperature)) * 10 + .5);
                slot[0] = temp & 255; slot[1] = temp >> 8;
            } else if (o->temperature_gap) slot[0] = slot[1] = 255;
            if (slot[2] != 255) slot[2] = isfinite(o->heater) ? (uint8_t)(o->heater + .5) : 255;
            if (slot[3] != 255) slot[3] = isfinite(o->flow) && !o->scale_gap ?
                (uint8_t)(fmax(0, fmin(2.5, o->flow)) * 100 + .5) : 255;
            f->graph.pump_trace[bin] = isfinite(o->pump) ? (uint8_t)o->pump : 255;
            if (f->graph.pressure_trace[bin] != 255)
                f->graph.pressure_trace[bin] = isfinite(o->pressure) && !o->pressure_gap ?
                    (uint8_t)(fmax(0, fmin(16, o->pressure)) * 10 + .5) : 255;
            const bool finishing = o->phase == COFFEE_SHOT_LIVE_TAIL;
            const uint64_t machine_end = finishing && o->end_us ?
                o->end_us : o->now_us;
            f->value[COFFEE_DISPLAY_FIELD_total_time] =
                coffee_display_elapsed_ms(machine_end, m->machine_start_us) / 1000.0;
            f->value[COFFEE_DISPLAY_FIELD_coffee_time] = o->cup_valid ?
                coffee_display_elapsed_ms(machine_end, o->cup_us) / 1000.0 : NAN;
            double coffee_time = f->value[COFFEE_DISPLAY_FIELD_coffee_time];
            f->value[COFFEE_DISPLAY_FIELD_average_flow] =
                m->weight_valid && coffee_time > 0 ? m->weight / coffee_time : NAN;
            f->bloom_start_ms = coffee_display_elapsed_ms(o->bloom_start_us, m->plot_start_us);
            f->bloom_end_ms = coffee_display_elapsed_ms(o->bloom_end_us ? o->bloom_end_us :
                o->bloom_start_us ? o->now_us : 0, m->plot_start_us);
            f->pump_start_ms = coffee_display_elapsed_ms(m->machine_start_us, m->plot_start_us);
            coffee_display_model_phases(m, machine_end,
                finishing ? o->now_us : 0, finishing);
            ++m->trace_revision;
        } else if (f->view == COFFEE_DISPLAY_BREW) {
            const uint64_t end = o->end_us ? o->end_us : o->now_us;
            if (o->normal_start_us) m->normal_start_us = o->normal_start_us;
            const bool has_tail = o->tail_end_us > end;
            const uint64_t trace_end = has_tail ? o->tail_end_us : end;
            coffee_display_model_phases(m, end, trace_end, has_tail);
            f->observed_ms = coffee_display_elapsed_ms(trace_end, m->plot_start_us);
            double duration = coffee_display_elapsed_ms(end, m->machine_start_us) / 1000.0;
            f->value[COFFEE_DISPLAY_FIELD_total_time] = duration;
            f->value[COFFEE_DISPLAY_FIELD_coffee_time] = m->cup_us ?
                coffee_display_elapsed_ms(end, m->cup_us) / 1000.0 : NAN;
            double coffee_time = f->value[COFFEE_DISPLAY_FIELD_coffee_time];
            f->value[COFFEE_DISPLAY_FIELD_average_flow] = m->weight_valid && coffee_time > 0 ?
                m->weight / coffee_time : NAN;
            f->view = duration >= 5 ? COFFEE_DISPLAY_RESULT : COFFEE_DISPLAY_READY;
            m->result_since_us = o->now_us;
        } else if (f->view == COFFEE_DISPLAY_RESULT &&
                   o->now_us - m->result_since_us >= 60000000ULL) {
            f->view = COFFEE_DISPLAY_READY;
        }
    }
    m->machine_on = on;
    f->temperature_state = on ? coffee_machine_temperature_state(
        o->temperature, o->target) : COFFEE_MACHINE_TIMER_OFF;
    m->ready = f->temperature_state == COFFEE_MACHINE_TIMER_READY;
    m->last_observed_us = o->now_us;
    f->value[COFFEE_DISPLAY_FIELD_machine_on] = on;
    f->value[COFFEE_DISPLAY_FIELD_ready] = m->ready;
    f->value[COFFEE_DISPLAY_FIELD_cold] = m->cold;
    f->value[COFFEE_DISPLAY_FIELD_temperature] = o->sample_age_ms <= 5000 ? o->temperature : NAN;
    f->value[COFFEE_DISPLAY_FIELD_target] = o->target;
    f->value[COFFEE_DISPLAY_FIELD_heater] = o->heater;
    f->value[COFFEE_DISPLAY_FIELD_flow] = o->flow;
    f->value[COFFEE_DISPLAY_FIELD_pressure] = o->pressure;
    f->value[COFFEE_DISPLAY_FIELD_pump] = o->pump;
    f->value[COFFEE_DISPLAY_FIELD_shot_loading] = on && loading;
    f->value[COFFEE_DISPLAY_FIELD_brew_mode_elapsed] =
        f->view == COFFEE_DISPLAY_BREW && m->brew_mode_start_us &&
        o->now_us >= m->brew_mode_start_us ?
        (o->now_us - m->brew_mode_start_us) / 1000000.0 : NAN;
}

#ifdef __cplusplus
extern "C" {
#endif
bool coffee_data_plane_display_model(coffee_display_model_t *model);
void coffee_data_plane_display_context(const coffee_display_frame_t *frame);
void coffee_data_plane_display_profile(coffee_display_profile_t *profile);
#ifdef __cplusplus
}
#endif
#endif
