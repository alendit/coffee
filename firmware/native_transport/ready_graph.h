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

static inline void coffee_temperature_graph_emit(
    const double *temperatures, size_t temperature_count,
    const double *heaters, size_t heater_count, double target,
    int canvas_width, int canvas_height,
    coffee_ready_emit_fn emit, void *context) {
    coffee_display_graph_layout_t layout = {};
    if (!coffee_display_graph_layout_for_canvas(
            (uint16_t)canvas_width, (uint16_t)canvas_height, false, &layout))
        return;
    const int left = layout.left;
    const int top = layout.top;
    const int width = layout.width;
    const int height = layout.height;
    const uint16_t line = 0x3229, muted = 0xa5d6;
    const uint16_t accent = 0x9f18, amber = 0xfdee;
    size_t count = temperature_count > heater_count ? temperature_count : heater_count;
    if (count > 60) count = 60;
    double minimum = 0, maximum = 100;
    if (isfinite(target)) {
        minimum = fmin(target, fmax(85, target - 20));
        maximum = target + 5;
    }
    for (size_t i = 0; i < count && i < temperature_count; ++i) {
        const double value = temperatures[i];
        if (!isfinite(value)) continue;
        if (value - 2 < minimum) minimum = value - 2;
        if (value + 2 > maximum) maximum = value + 2;
    }
    emit(context, COFFEE_READY_LINE, left, top, left + width, top, line, NULL);
    emit(context, COFFEE_READY_LINE, left, top + height,
         left + width, top + height, line, NULL);
    const int middle_y = top + height / 2;
    emit(context, COFFEE_READY_LINE, left - 3, middle_y, left, middle_y, line, NULL);
    emit(context, COFFEE_READY_LINE, left + width, middle_y,
         left + width + 3, middle_y, line, NULL);
    if (isfinite(target)) {
        const int y = coffee_ready_temperature_y(target, minimum, maximum,
                                                  top, height);
        emit(context, COFFEE_READY_LINE, left, y, left + width, y, muted, NULL);
    }
    emit(context, COFFEE_READY_FONT, 0, 0, 0, 0, 0, "Font0");
    char text[24];
    snprintf(text, sizeof(text), "%.0fC", maximum);
    emit(context, COFFEE_READY_COLOR, 0, 0, 0, 0, accent, NULL);
    emit(context, COFFEE_READY_TEXT, layout.left_axis_x,
         layout.upper_axis_y[0], 0, 0, 0, text);
    snprintf(text, sizeof(text), "%.0fC", minimum);
    emit(context, COFFEE_READY_TEXT, layout.left_axis_x,
         layout.lower_axis_y[0], 0, 0, 0, text);
    emit(context, COFFEE_READY_COLOR, 0, 0, 0, 0, muted, NULL);
    emit(context, COFFEE_READY_TEXT, layout.right_axis_x,
         layout.upper_axis_y[0], 0, 0, 0, "100%");
    emit(context, COFFEE_READY_TEXT, layout.right_axis_x,
         layout.lower_axis_y[0], 0, 0, 0, "0%");
    emit(context, COFFEE_READY_TEXT, left, layout.time_axis_y,
         0, 0, 0, "-60s");
    emit(context, COFFEE_READY_TEXT_RIGHT, left + width,
         layout.time_axis_y, 0, 0, 0, "now");
    int previous_temperature = 0, previous_heater = 0;
    int previous_x = 0, temperature_y = 0, heater_y = 0;
    for (size_t i = 0; i < count; ++i) {
        const int x = left + (count <= 1 ? 0 : (int)i * width / ((int)count - 1));
        const double temperature = i < temperature_count ? temperatures[i] : NAN;
        if (!isfinite(temperature)) previous_temperature = 0;
        else {
            int y = coffee_ready_temperature_y(temperature, minimum, maximum,
                                               top, height);
            emit(context, previous_temperature ? COFFEE_READY_LINE : COFFEE_READY_DOT,
                 previous_temperature ? previous_x : x,
                 previous_temperature ? temperature_y : y,
                 previous_temperature ? x : 1, previous_temperature ? y : 0,
                 accent, NULL);
            previous_temperature = 1;
            temperature_y = y;
        }
        const double heater = i < heater_count ? heaters[i] : NAN;
        if (!isfinite(heater)) previous_heater = 0;
        else {
            const int percent = heater <= 0 ? 0 : heater >= 100 ? 100 : (int)heater;
            int y = top + height - percent * height / 100;
            emit(context, previous_heater ? COFFEE_READY_LINE : COFFEE_READY_DOT,
                 previous_heater ? previous_x : x, previous_heater ? heater_y : y,
                 previous_heater ? x : 1, previous_heater ? y : 0, amber, NULL);
            previous_heater = 1;
            heater_y = y;
        }
        previous_x = x;
    }
}

static inline void coffee_ready_graph_emit(
    const double *temperatures, size_t temperature_count,
    const double *heaters, size_t heater_count, double target,
    int canvas_width, int canvas_height,
    coffee_ready_emit_fn emit, void *context) {
    coffee_temperature_graph_emit(temperatures, temperature_count, heaters, heater_count,
        target, canvas_width, canvas_height, emit, context);
}
#endif
