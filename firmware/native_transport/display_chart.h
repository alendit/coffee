#ifndef COFFEE_DISPLAY_CHART_H
#define COFFEE_DISPLAY_CHART_H

#include <math.h>
#include <stdio.h>
#include "display_graph_layout.h"
#include "display_palette.h"

/* The retained canvas and the editor's command list use the same chart.
 * Sources supply points in display time and physical units, never pixels. */
enum {
    COFFEE_CHART_LINE, COFFEE_CHART_DOT, COFFEE_CHART_FONT, COFFEE_CHART_COLOR,
    COFFEE_CHART_TEXT, COFFEE_CHART_TEXT_RIGHT, COFFEE_CHART_MEASURE
};
typedef int (*coffee_chart_emit_fn)(void *, unsigned, int, int, int, int,
                                    uint16_t, const char *);

typedef enum {
    COFFEE_CHART_ROLLING, COFFEE_CHART_BREW, COFFEE_CHART_REVIEW
} coffee_chart_mode_t;

typedef struct {
    coffee_display_graph_layout_t layout;
    uint32_t span_ms, zero_ms;
    coffee_chart_mode_t mode;
    coffee_chart_emit_fn emit;
    void *context;
    float goal;
    uint32_t target_ms, exit_ms;
} coffee_chart_t;

typedef struct {
    uint32_t at_ms;
    double value;
    bool break_before;
} coffee_chart_point_t;

typedef enum {
    COFFEE_CHART_READING, COFFEE_CHART_WEIGHT, COFFEE_CHART_PUMP,
    COFFEE_CHART_HEAT, COFFEE_CHART_TARGET
} coffee_chart_trace_t;

typedef struct {
    coffee_chart_trace_t trace;
    size_t count;
    coffee_chart_point_t (*point)(const void *, size_t);
    const void *source;
} coffee_chart_series_t;

typedef struct {
    int minimum, maximum;
    const char *unit;
    coffee_chart_series_t series;
    const coffee_chart_series_t *target;
} coffee_chart_lane_t;

static inline int coffee_chart_x(const coffee_chart_t *chart, uint32_t ms) {
    const coffee_display_graph_layout_t *area = &chart->layout;
    if (ms >= chart->span_ms) return area->left + area->width;
    return area->left + (int)(((uint64_t)ms * area->width + chart->span_ms / 2) / chart->span_ms);
}

static inline void coffee_chart_line(const coffee_chart_t *chart, int x, int y,
                                     int end_x, int end_y, uint16_t color) {
    chart->emit(chart->context, COFFEE_CHART_LINE, x, y, end_x, end_y, color, NULL);
}

/* Carry dash phase in screen pixels across source intervals. In particular,
 * changing the bin width must not stretch a pressure target's dashes. */
static inline int coffee_chart_dash(const coffee_chart_t *chart, int x, int y,
                                     int end_x, int end_y, int phase) {
    const int dx = end_x - x, dy = end_y - y;
    const int rise = dy < 0 ? -dy : dy;
    const int length = dx > rise ? dx : rise;
    for (int i = 0; i < length;) {
        int next = i + (phase < 5 ? 5 : 9) - phase;
        if (next > length) next = length;
        if (phase < 5)
            coffee_chart_line(chart, x + dx * i / length, y + dy * i / length,
                              x + dx * (next - 1) / length, y + dy * (next - 1) / length,
                              kDisplayTarget);
        phase = (phase + next - i) % 9;
        i = next;
    }
    return phase;
}

static inline int coffee_chart_y(const coffee_chart_lane_t *lane, double value,
                                 int top, int height, double scale) {
    if (value >= lane->maximum) return top;
    if (value <= lane->minimum) return top + height;
    return top + height - (int)((value - lane->minimum) * scale + .5);
}

static inline void coffee_chart_trace(const coffee_chart_t *chart,
        const coffee_chart_lane_t *lane, const coffee_chart_series_t *series,
        int top, int height) {
    const bool target = series->trace == COFFEE_CHART_TARGET;
    const bool stepped = series->trace == COFFEE_CHART_PUMP || series->trace == COFFEE_CHART_HEAT;
    const uint16_t color = target ? kDisplayTarget :
        series->trace == COFFEE_CHART_HEAT ? kDisplayAmber :
        series->trace == COFFEE_CHART_PUMP ? kDisplayPump :
        series->trace == COFFEE_CHART_WEIGHT ? kDisplayWeight : kDisplayBlue;
    const double scale = (double)height / (lane->maximum - lane->minimum);
    int last_x = -1, last_y = 0, phase = 0;
    bool any = false;
    for (size_t i = 0; i < series->count; ++i) {
        const coffee_chart_point_t point = series->point(series->source, i);
        if (point.at_ms > chart->span_ms) break;
        if (point.break_before) last_x = -1;
        if (!isfinite(point.value)) {
            last_x = -1;
            continue;
        }
        const int x = coffee_chart_x(chart, point.at_ms);
        const int y = coffee_chart_y(lane, point.value, top, height, scale);
        if (last_x < 0) {
            phase = 0;
            if (target) coffee_chart_line(chart, x, y, x, y, color);
            else chart->emit(chart->context, COFFEE_CHART_DOT, x, y, 1, 0, color, NULL);
        } else if (target) {
            phase = coffee_chart_dash(chart, last_x, last_y, x, y, phase);
        } else if (stepped) {
            coffee_chart_line(chart, last_x, last_y, x, last_y, color);
            if (last_y != y) coffee_chart_line(chart, x, last_y, x, y, color);
        } else {
            coffee_chart_line(chart, last_x, last_y, x, y, color);
            // Thicken across the slope, including nearly vertical ramps.
            const int rise = y > last_y ? y - last_y : last_y - y;
            if (rise > x - last_x)
                coffee_chart_line(chart, last_x + 1, last_y, x + 1, y, color);
            else coffee_chart_line(chart, last_x, last_y - 1, x, y - 1, color);
        }
        any = true;
        last_x = x;
        last_y = y;
    }
    if (target) return;
    // A missing thermal channel must not obscure the other trace or target.
    if (!any && chart->mode != COFFEE_CHART_ROLLING)
        chart->emit(chart->context, COFFEE_CHART_TEXT, chart->layout.left + 8,
                    top + height / 2 - 5, 0, 0, 0, "Unavailable");
    else if (chart->mode != COFFEE_CHART_REVIEW && last_x >= 0)
        chart->emit(chart->context, COFFEE_CHART_DOT, last_x, last_y, 3, 0, color, NULL);
}

/* A thermal plot can have either axis or both. Draw one grid and keep
 * the solid reading visible where it crosses a stepped heater request. */
static inline void coffee_chart_lane(const coffee_chart_t *chart,
        const coffee_chart_lane_t *lane, const coffee_chart_lane_t *heater,
        int top, int height) {
    const int left = chart->layout.left, right = left + chart->layout.width;
    const int steps = height < 30 ? 1 : height < 50 ? 2 : 4;
    const bool rolling = chart->mode == COFFEE_CHART_ROLLING;
    const int grid_bias = chart->layout.right_axis_x ? steps / 2 : 0;
    const int scale_x = left - (rolling ? 7 : 6);
    if (rolling && lane)
        chart->emit(chart->context, COFFEE_CHART_COLOR, 0, 0, 0, 0, kDisplayBlue, NULL);
    char label[24];
    for (int i = 0; i <= steps; ++i) {
        const int y = top + (i * height + grid_bias) / steps;
        coffee_chart_line(chart, left, y, right, y, kDisplayGrid);
        if (!lane) continue;
        if (!i) {
            snprintf(label, sizeof(label), "%d%s", lane->maximum, lane->unit);
            if (chart->emit(chart->context, COFFEE_CHART_MEASURE, 0, 0, 0, 0, 0, label) > scale_x - 3) {
                snprintf(label, sizeof(label), "%d", lane->maximum);
                chart->emit(chart->context, COFFEE_CHART_TEXT_RIGHT, scale_x, y + 8, 0, 0, 0, lane->unit);
            }
        } else if (i == steps) snprintf(label, sizeof(label), "%d", lane->minimum);
        else if (steps == 4 && i == 2) {
            const int sum = lane->maximum + lane->minimum;
            if (sum % 2) snprintf(label, sizeof(label), "%.1f", sum * .5);
            else snprintf(label, sizeof(label), "%d", sum / 2);
        } else continue;
        chart->emit(chart->context, COFFEE_CHART_TEXT_RIGHT, scale_x, y - 6, 0, 0, 0, label);
    }
    if (chart->mode == COFFEE_CHART_BREW && lane) {
        if (isfinite(chart->goal)) {
            const int y = coffee_chart_y(lane, chart->goal, top, height,
                (double)height / (lane->maximum - lane->minimum));
            coffee_chart_dash(chart, left, y, right, y, 0);
        }
        const uint32_t clocks[] = {chart->target_ms, chart->exit_ms};
        for (unsigned i = 0; i < 2; ++i) {
            if (!clocks[i]) continue;
            const int x = coffee_chart_x(chart, chart->zero_ms + clocks[i]);
            coffee_chart_dash(chart, x, top, x, top + height, 0);
        }
    }
    if (lane && lane->target) coffee_chart_trace(chart, lane, lane->target, top, height);
    if (heater) {
        chart->emit(chart->context, COFFEE_CHART_COLOR, 0, 0, 0, 0, kDisplayAmber, NULL);
        static const char *const labels[] = {"100%", "50%", "0%"};
        for (int i = 0; i < 3; ++i)
            chart->emit(chart->context, COFFEE_CHART_TEXT, chart->layout.right_axis_x,
                        top + i * height / 2 - 6, 0, 0, 0, labels[i]);
        coffee_chart_trace(chart, heater, &heater->series, top, height);
    }
    if (lane) coffee_chart_trace(chart, lane, &lane->series, top, height);
}

/* A rolling minute ends at zero. Its heater request shares the temperature
 * grid. Shot reviews stack pressure and weight on one elapsed time axis. */
static inline void coffee_chart_draw(const coffee_chart_t *chart,
        const coffee_chart_lane_t *primary, const coffee_chart_lane_t *secondary) {
    const coffee_display_graph_layout_t *area = &chart->layout;
    chart->emit(chart->context, COFFEE_CHART_FONT, 0, 0, 0, 0, 0, "DejaVu12");
    chart->emit(chart->context, COFFEE_CHART_COLOR, 0, 0, 0, 0, kDisplayMuted, NULL);
    const uint32_t span = chart->span_ms;
    if (!span) return;
    // Keep ticks stable across gaps in heater data. The right gutter also
    // leaves space to center "now" on the newest sample.
    const uint32_t step = area->right_axis_x ? (area->width > 200 ? 15000 : 20000) :
        span < 5000 ? 1000 : span < 12000 ? 2000 :
        ((span - 1) / (area->width > 200 ? 30000 : 20000) + 1) * 5000;
    int edge = 0;
    for (uint32_t at = chart->zero_ms % step; at <= span; at += step) {
        const int x = coffee_chart_x(chart, at);
        coffee_chart_line(chart, x, area->top, x, area->top + area->height, kDisplayGrid);
        char label[16];
        if (chart->mode == COFFEE_CHART_ROLLING && at == span) strcpy(label, "now");
        else snprintf(label, sizeof(label), "%ds", ((int)at - (int)chart->zero_ms) / 1000);
        const int width = chart->emit(chart->context, COFFEE_CHART_MEASURE, 0, 0, 0, 0, 0, label);
        const int limit = area->left + area->width + 9 - width;
        int left = x - width / 2;
        if (!area->right_axis_x && left > limit) left = limit;
        if (left >= edge + 5) {
            chart->emit(chart->context, COFFEE_CHART_TEXT, left, area->time_axis_y, 0, 0, 0, label);
            edge = left + width;
        }
        if (span - at < step) break;
    }
    if (chart->mode == COFFEE_CHART_REVIEW && secondary) {
        const int lower = (area->height - 15) / 2;
        coffee_chart_lane(chart, primary, NULL, area->top, area->height - lower - 15);
        coffee_chart_lane(chart, secondary, NULL, area->top + area->height - lower, lower);
    } else {
        coffee_chart_lane(chart, primary, secondary, area->top, area->height);
    }
}
#endif
