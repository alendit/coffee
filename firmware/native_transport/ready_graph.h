#ifndef COFFEE_READY_GRAPH_H
#define COFFEE_READY_GRAPH_H

#include <limits.h>
#include "display_chart.h"

/* Retained samples use monotonic times. The editor's array API supplies
 * one value per second, newest last. Both keep a full minute on screen. */
enum { COFFEE_THERMAL_SPAN_MS = 60000 };

typedef struct {
    const double *values;
    size_t count;
    const uint64_t *timestamps;
    size_t first, end;
} coffee_thermal_samples_t;

static inline uint32_t coffee_thermal_ms(uint64_t age_us) {
    return age_us >= 60000000ULL ? 0 : COFFEE_THERMAL_SPAN_MS - (uint32_t)((age_us + 500) / 1000);
}

static inline coffee_chart_point_t coffee_thermal_point(const void *source, size_t index) {
    const coffee_thermal_samples_t *samples = (const coffee_thermal_samples_t *)source;
    const size_t i = samples->first + index;
    const uint64_t *times = samples->timestamps;
    const size_t last = samples->end - 1;
    const uint64_t age = times ? times[last] - times[i] : (last - i) * 1000000ULL;
    const coffee_chart_point_t point = {coffee_thermal_ms(age),
        i < samples->count ? samples->values[i] : NAN,
        times && index && times[i] - times[i - 1] >= 2000000ULL};
    return point;
}

static inline coffee_chart_point_t coffee_thermal_target(const void *source, size_t index) {
    const coffee_chart_point_t point = {index ? (uint32_t)COFFEE_THERMAL_SPAN_MS : 0U,
                                      *(const double *)source, false};
    return point;
}

static inline coffee_chart_t coffee_thermal_chart(int width, int height,
        bool temperature, bool heat, coffee_chart_emit_fn emit, void *context) {
    coffee_display_graph_layout_t area = coffee_display_chart_layout(width, height, false);
    if (heat) {
        // Leave space for both scales, or just the first time label at left.
        area.left = temperature ? 55 : 22;
        area.width = width - area.left - 55;
        area.right_axis_x = area.left + area.width + 8;
    }
    const coffee_chart_t chart = {area,
        COFFEE_THERMAL_SPAN_MS, COFFEE_THERMAL_SPAN_MS, COFFEE_CHART_ROLLING, emit, context,
        NAN, 0, 0};
    return chart;
}

static inline void coffee_temperature_graph_emit(
    const coffee_chart_t *chart,
    const double *temperatures, size_t temperature_count,
    const double *heaters, size_t heater_count, double target,
    const uint64_t *timestamps) {
    size_t count = temperature_count > heater_count ? temperature_count : heater_count;
    if (count > 60) count = 60;
    if (!count || !timestamps || !timestamps[count - 1]) timestamps = NULL;
    size_t first = 0;
    while (timestamps && first < count && timestamps[count - 1] - timestamps[first] > 60000000ULL)
        ++first;
    if (!isfinite(target)) target = NAN;
    double minimum = target, maximum = target;
    bool heat = false;
    for (size_t i = first; i < count; ++i) {
        if (i < heater_count && isfinite(heaters[i])) heat = true;
        if (i >= temperature_count || !isfinite(temperatures[i])) continue;
        minimum = fmin(minimum, temperatures[i]);
        maximum = fmax(maximum, temperatures[i]);
    }
    const coffee_thermal_samples_t heater = {heaters, heater_count, timestamps, first, count};
    const coffee_chart_lane_t request = {0, 100, "%",
        {COFFEE_CHART_HEAT, count - first, coffee_thermal_point, &heater}, NULL};
    // The editor can supply arbitrary floats. Leave room for padding and
    // for the integer midpoint and range calculations on the axis.
    if (!isfinite(minimum) || minimum < INT_MIN / 4 || maximum > INT_MAX / 4) {
        if (heat) coffee_chart_draw(chart, NULL, &request);
        return;
    }
    const double padding = fmax(2, (maximum - minimum) / 10);
    const coffee_thermal_samples_t reading = {temperatures, temperature_count, timestamps, first, count};
    const coffee_chart_series_t reference = {COFFEE_CHART_TARGET, 2, coffee_thermal_target, &target};
    const coffee_chart_lane_t temperature = {(int)floor(minimum - padding),
        (int)ceil(maximum + padding), " C",
        {COFFEE_CHART_READING, count - first, coffee_thermal_point, &reading},
        isfinite(target) ? &reference : NULL};
    coffee_chart_draw(chart, &temperature, heat ? &request : NULL);
}

static inline void coffee_ready_graph_emit(
    const double *temperatures, size_t temperature_count,
    const double *heaters, size_t heater_count, double target,
    int canvas_width, int canvas_height,
    coffee_chart_emit_fn emit, void *context) {
    if (!((canvas_width == 320 && canvas_height == 240) ||
          (canvas_width == 240 && canvas_height == 320))) return;
    const coffee_chart_t chart = coffee_thermal_chart(canvas_width, canvas_height,
        temperature_count || isfinite(target), heater_count != 0, emit, context);
    coffee_temperature_graph_emit(&chart, temperatures, temperature_count,
        heaters, heater_count, target, NULL);
}
#endif
