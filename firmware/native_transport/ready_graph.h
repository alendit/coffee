#ifndef COFFEE_READY_GRAPH_H
#define COFFEE_READY_GRAPH_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "display_graph_layout.h"

/* Emit the existing ready graph primitives without running its per-point
 * numerical and coordinate loops in the Python display worker. */
enum {
    COFFEE_READY_LINE, COFFEE_READY_DOT, COFFEE_READY_FONT,
    COFFEE_READY_COLOR, COFFEE_READY_TEXT, COFFEE_READY_TEXT_RIGHT
};
typedef void (*coffee_ready_emit_fn)(void *, unsigned, int, int, int, int,
                                    uint16_t, const char *);

static inline int coffee_ready_round_even(double value) {
    const int lower = (int)floor(value);
    const double fraction = value - lower;
    return lower + (fraction > 0.5 ||
                    (fraction == 0.5 && lower % 2 != 0));
}

static inline int coffee_ready_temperature_y(double value, double minimum,
                                              double maximum, int top, int height) {
    const double span = maximum - minimum;
    if (!isfinite(value) || !isfinite(span) || span <= 0) return top + height / 2;
    const double scaled = (value - minimum) / span;
    if (!isfinite(scaled)) return top + height / 2;
    if (scaled <= 0) return top + height;
    if (scaled >= 1) return top;
    return top + height - coffee_ready_round_even(scaled * height);
}

/* Keep a fixed minute on screen even while the history is still filling.
 * The retained display has monotonic sample times. The editor's array API
 * supplies one value per second, newest last. */
static inline int coffee_thermal_x(const coffee_display_graph_layout_t *layout,
                                   uint64_t age_us) {
    if (age_us > 60000000ULL) age_us = 60000000ULL;
    return layout->left + layout->width -
        (int)((age_us * layout->width + 30000000ULL) / 60000000ULL);
}

static inline void coffee_temperature_graph_emit(
    const double *temperatures, size_t temperature_count,
    const double *heaters, size_t heater_count, double target,
    const uint64_t *timestamps, int canvas_width, int canvas_height,
    coffee_ready_emit_fn emit, void *context) {
    if (!((canvas_width == 320 && canvas_height == 240) ||
          (canvas_width == 240 && canvas_height == 320))) return;
    const coffee_display_graph_layout_t layout =
        coffee_display_thermal_layout(canvas_width, canvas_height);
    const int left = layout.left, right = left + layout.width, top = layout.top;
    const uint16_t line = 0x3229, muted = 0xa5d6;
    const uint16_t accent = 0x66d7, amber = 0xfdee;
    size_t count = temperature_count > heater_count ? temperature_count : heater_count;
    if (count > 60) count = 60;
    const uint64_t now = timestamps && count ? timestamps[count - 1] : 0;
    size_t first = 0;
    while (first < count && now && now - timestamps[first] > 60000000ULL) ++first;
    double minimum = target, maximum = target;
    bool heat = false;
    for (size_t i = first; i < count; ++i) {
        if (i < heater_count && isfinite(heaters[i])) heat = true;
        if (i >= temperature_count || !isfinite(temperatures[i])) continue;
        minimum = fmin(minimum, temperatures[i]);
        maximum = fmax(maximum, temperatures[i]);
    }
    const bool temperature = isfinite(minimum);
    if (!temperature && !heat) return;
    const int bottom = temperature ? top + layout.height : layout.time_axis_y - 5;
    const int height = bottom - top;
    const int heat_bottom = layout.time_axis_y - 5;
    const int heat_height = temperature ? 9 : height;
    const double padding = fmax(2, (maximum - minimum) / 10);
    minimum = temperature ? floor(minimum - padding) : 0;
    maximum = temperature ? ceil(maximum + padding) : 100;

    emit(context, COFFEE_READY_LINE, left, top, right, top, line, NULL);
    emit(context, COFFEE_READY_LINE, left, bottom, right, bottom, line, NULL);
    if (isfinite(target)) {
        const int y = coffee_ready_temperature_y(target, minimum, maximum, top, height);
        for (int x = left; x < right; x += 10)
            emit(context, COFFEE_READY_LINE, x, y, x + 5 < right ? x + 5 : right, y, muted, NULL);
    }
    emit(context, COFFEE_READY_FONT, 0, 0, 0, 0, 0, "DejaVu12");
    emit(context, COFFEE_READY_COLOR, 0, 0, 0, 0, muted, NULL);
    char text[24];
    snprintf(text, sizeof(text), "%.0f%s", maximum, temperature ? " C" : "%");
    emit(context, COFFEE_READY_TEXT_RIGHT, left - 7, top - 6, 0, 0, 0, text);
    snprintf(text, sizeof(text), "%.0f%s", minimum, temperature ? " C" : "%");
    emit(context, COFFEE_READY_TEXT_RIGHT, left - 7, bottom - 6, 0, 0, 0, text);
    emit(context, COFFEE_READY_TEXT, left, layout.time_axis_y, 0, 0, 0, "-60 s");
    emit(context, COFFEE_READY_TEXT_RIGHT, right, layout.time_axis_y, 0, 0, 0, "now");

    bool previous_temperature = false, previous_heater = false;
    int previous_x = 0, temperature_y = 0, heater_y = 0;
    for (size_t i = first; i < count; ++i) {
        const uint64_t age = now ? now - timestamps[i] : (count - 1 - i) * 1000000ULL;
        const int x = coffee_thermal_x(&layout, age);
        if (now && i > first && timestamps[i] - timestamps[i - 1] >= 2000000ULL)
            previous_temperature = previous_heater = false;
        const double value = i < temperature_count ? temperatures[i] : NAN;
        if (!isfinite(value)) previous_temperature = false;
        else {
            const int y = coffee_ready_temperature_y(value, minimum, maximum, top, height);
            emit(context, previous_temperature ? COFFEE_READY_LINE : COFFEE_READY_DOT,
                 previous_temperature ? previous_x : x, previous_temperature ? temperature_y : y,
                 previous_temperature ? x : 1, previous_temperature ? y : 0, accent, NULL);
            previous_temperature = true;
            temperature_y = y;
        }
        const double heater = i < heater_count ? heaters[i] : NAN;
        if (!isfinite(heater)) previous_heater = false;
        else {
            const int percent = heater <= 0 ? 0 : heater >= 100 ? 100 : (int)heater;
            const int y = heat_bottom - percent * heat_height / 100;
            emit(context, previous_heater ? COFFEE_READY_LINE : COFFEE_READY_DOT,
                 previous_heater ? previous_x : x, previous_heater ? heater_y : y,
                 previous_heater ? x : 1, previous_heater ? y : 0, amber, NULL);
            previous_heater = true;
            heater_y = y;
        }
        previous_x = x;
    }
    if (previous_temperature)
        emit(context, COFFEE_READY_DOT, previous_x, temperature_y, 2, 0, accent, NULL);
}

static inline void coffee_ready_graph_emit(
    const double *temperatures, size_t temperature_count,
    const double *heaters, size_t heater_count, double target,
    int canvas_width, int canvas_height,
    coffee_ready_emit_fn emit, void *context) {
    coffee_temperature_graph_emit(temperatures, temperature_count, heaters, heater_count,
        target, NULL, canvas_width, canvas_height, emit, context);
}
#endif
