#ifndef COFFEE_DISPLAY_SHOT_PLOT_HPP
#define COFFEE_DISPLAY_SHOT_PLOT_HPP

#include "display_model.h"
#include "display_chart.h"

template <typename Canvas>
static void display_shot_band(Canvas &canvas, const coffee_chart_t &plot, uint32_t start,
        uint32_t end, unsigned index, bool selected, bool outside = false) {
    const auto &layout = plot.layout;
    if (start >= plot.span_ms || end < start) return;
    const int left = coffee_chart_x(&plot, start);
    const int width = coffee_chart_x(&plot, end) - left;
    const uint16_t background = selected ? kDisplayStageSelected : outside ? kDisplayBackground :
        index % 2 ? kDisplayStageAlternate : kDisplayStage;
    canvas.fillRect(left, layout.top, width > 0 ? width : 1, layout.height, background);
    if (plot.mode == COFFEE_CHART_REVIEW)
        canvas.fillRect(left, layout.footer_y, width > 2 ? width - 2 : 1, 8,
                        selected ? kDisplayBlue : outside ? kDisplayPending :
                        width < 3 ? kDisplayText : kDisplayAccent);
}

template <typename Canvas>
static void display_shot_stages(Canvas &canvas, const coffee_chart_t &plot, const coffee_display_frame_t &frame) {
    const bool review = plot.mode == COFFEE_CHART_REVIEW;
    unsigned count = frame.stage_count, current = frame.stage_entries;
    if (count) {
        // Paint backwards so a stage shorter than a pixel survives at
        // the leading edge of its successor. Touch uses the same rounding.
        for (unsigned i = frame.stage_entries; i-- > 0;) {
            const uint32_t end = i + 1 < frame.stage_entries ? frame.stage_start_ms[i + 1] : frame.stage_end_ms;
            display_shot_band(canvas, plot, frame.pump_start_ms + frame.stage_start_ms[i],
                frame.pump_start_ms + end, i, review ? frame.inspected_stage_plus_one == i + 1 :
                i + 1 == current && !isfinite(frame.value[COFFEE_DISPLAY_FIELD_finishing_time]));
        }
        if (review) {
            const double seconds = frame.value[COFFEE_DISPLAY_FIELD_total_time];
            const int last = coffee_chart_x(&plot, frame.pump_start_ms + frame.stage_end_ms);
            const int end = isfinite(seconds) && seconds >= 0 ?
                coffee_chart_x(&plot, frame.pump_start_ms + (uint32_t)(seconds * 1000 + .5)) : coffee_chart_x(&plot, plot.span_ms);
            for (int x = last + 2; x < end; x += 5)
                canvas.fillRect(x, plot.layout.footer_y + 3, 2, 2, kDisplayMuted);
        }
    } else {
        const double *durations = frame.value + COFFEE_DISPLAY_FIELD_preheat_time;
        uint32_t at = 0;
        for (unsigned i = 0; i < 4; ++i) {
            if (!isfinite(durations[i]) || durations[i] < 0) continue;
            const uint32_t next = at + (uint32_t)(durations[i] * 1000 + .5);
            if (next > at) display_shot_band(canvas, plot, at, next, i,
                frame.inspected_stage_plus_one == i + 1, i == 0 || i == 3);
            at = next;
        }
        const bool preinfusion = frame.value[COFFEE_DISPLAY_FIELD_preinfusion] == 1;
        const bool loading = frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 1;
        count = 1 + preinfusion + (loading || durations[0] > 0);
        current = loading ? 1 : preinfusion && !isfinite(durations[2]) ? count - 1 : count;
        if (isfinite(durations[3])) current = ++count;
    }
    if (review) return;
    const int available = canvas.width() - 16;
    const double fraction = frame.value[COFFEE_DISPLAY_FIELD_stage_fraction];
    for (unsigned i = 0; i < count; ++i) {
        const int left = i * available / count;
        const int width = (i + 1) * available / count - left - 2;
        const bool active = i + 1 == current &&
            (!frame.stage_count || !isfinite(frame.value[COFFEE_DISPLAY_FIELD_finishing_time]));
        const bool measured = active && isfinite(fraction);
        const uint16_t color = active ? (measured ? kDisplayPending : kDisplayBlue) :
            i < current ? kDisplayAccent : kDisplayPending;
        canvas.fillRect(8 + left, plot.layout.footer_y, width, 8, color);
        if (measured) {
            const int filled = (int)(width * fmax(0, fmin(1, fraction)) + .5);
            canvas.fillRect(8 + left, plot.layout.footer_y, filled ? filled : 1, 8, kDisplayBlue);
        }
    }
}

static unsigned display_shot_peak(const uint8_t *bins, unsigned floor, unsigned step) {
    unsigned peak = floor;
    for (unsigned i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i)
        if (bins[i] < 254 && bins[i] > peak) peak = bins[i];
    return (peak + step - 1) / step * step;
}

// Each bin holds the last observation in that interval. Keep the recording
// origin here so the graph, selected band and stage strip share coordinates.
struct ShotSamples {
    const coffee_display_frame_t &frame;
    const uint8_t *bins;
    unsigned divisor;
};

static inline coffee_chart_point_t display_shot_point(const void *source, size_t i) {
    const auto &samples = *static_cast<const ShotSamples *>(source);
    const auto &frame = samples.frame;
    const uint32_t at = (uint64_t)i * frame.span_ms / (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
    if (at > frame.observed_ms) return {UINT32_MAX, NAN, false};
    const uint32_t close = (uint64_t)(i + 1) * frame.span_ms / (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
    const unsigned value = samples.bins[i];
    return {close < frame.observed_ms ? close : frame.observed_ms,
            value < 254 ? (double)value / samples.divisor : NAN, false};
}

static inline coffee_chart_series_t display_shot_series(const ShotSamples &samples,
                                                        coffee_chart_trace_t trace) {
    return {trace, COFFEE_DISPLAY_UI_GRAPH_BINS, display_shot_point, &samples};
}

template <typename Canvas>
static void display_shot_plot(Canvas &canvas, const coffee_display_frame_t &frame,
                              coffee_chart_emit_fn emit) {
    const bool review = frame.view != COFFEE_DISPLAY_BREW;
    if (review && frame.value[COFFEE_DISPLAY_FIELD_review_details] == 1) return;
    const auto layout = coffee_display_chart_layout(canvas.width(), canvas.height(), review);
    // Expand live in five-second steps. History fills the observed width.
    const uint32_t span = review ? frame.observed_ms :
        frame.observed_ms < 15000 ? 20000 : (frame.observed_ms / 5000 + 2) * 5000;
    if (!span) {
        canvas.drawString("No recording", layout.left, layout.top);
        return;
    }
    const coffee_chart_t chart = {layout, span, frame.pump_start_ms,
        review ? COFFEE_CHART_REVIEW : COFFEE_CHART_BREW, emit, &canvas};
    display_shot_stages(canvas, chart, frame);
    const auto &graph = frame.graph;
    const int pump = coffee_display_profile_pump(&frame);
    if (!review && (pump == COFFEE_PROFILE_PUMP_DRIVE || pump == COFFEE_PROFILE_PUMP_WATER_FLOW)) {
        const bool drive = pump == COFFEE_PROFILE_PUMP_DRIVE;
        const ShotSamples samples = {frame, drive ? graph.pump_trace : graph.inlet_trace, drive ? 1U : 10U};
        const int peak = drive ? 100 : (int)display_shot_peak(graph.inlet_trace, 60, 20) / 10;
        const coffee_chart_lane_t objective = {0, peak, drive ? "%" : "mL/s",
            display_shot_series(samples, drive ? COFFEE_CHART_PUMP : COFFEE_CHART_READING), nullptr};
        coffee_chart_draw(&chart, &objective, nullptr);
        return;
    }
    const ShotSamples grams = {frame, graph.weight_trace, 2};
    const coffee_chart_lane_t weight = {0, (int)display_shot_peak(graph.weight_trace, 20, 20) / 2, "g",
        display_shot_series(grams, COFFEE_CHART_WEIGHT), nullptr};
    if (!review && pump == COFFEE_PROFILE_PUMP_TIME) {
        coffee_chart_draw(&chart, &weight, nullptr);
        return;
    }
    const ShotSamples measured = {frame, graph.pressure_trace, 10};
    const ShotSamples commanded = {frame, graph.target_pressure_trace, 10};
    const auto target = display_shot_series(commanded, COFFEE_CHART_TARGET);
    const unsigned peak = display_shot_peak(graph.pressure_trace, 100, 20);
    const coffee_chart_lane_t pressure = {0, (int)display_shot_peak(graph.target_pressure_trace, peak, 20) / 10,
        "bar", display_shot_series(measured, COFFEE_CHART_READING), &target};
    coffee_chart_draw(&chart, &pressure, review ? &weight : nullptr);
}
#endif
