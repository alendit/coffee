#ifndef COFFEE_DISPLAY_SHOT_PLOT_HPP
#define COFFEE_DISPLAY_SHOT_PLOT_HPP

#include "display_model.h"
#include "display_chart.h"

template <typename Canvas>
static void display_shot_band(Canvas &canvas, const coffee_chart_t &plot, uint32_t start,
        uint32_t end, unsigned index, bool selected) {
    const auto &layout = plot.layout;
    if (start >= plot.span_ms || end < start) return;
    const int left = coffee_chart_x(&plot, start);
    const int width = coffee_chart_x(&plot, end) - left;
    const auto &color = kDisplayStages[index % kDisplayStageColors];
    canvas.fillRect(left, layout.top, width > 0 ? width : 1, layout.height,
                    selected ? color.selected : color.band);
    if (plot.mode == COFFEE_CHART_REVIEW) {
        const int length = width > 2 ? width - 2 : 1;
        canvas.fillRect(left, layout.footer_y, length, 8, color.ink);
        if (selected) canvas.fillRect(left, layout.footer_y + 6, length, 2, kDisplayText);
    }
}

template <typename Canvas>
static void display_shot_stages(Canvas &canvas, const coffee_chart_t &plot, const coffee_display_frame_t &frame) {
    const bool review = plot.mode == COFFEE_CHART_REVIEW;
    const bool loading = !review && frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 1;
    const bool finishing = isfinite(frame.value[COFFEE_DISPLAY_FIELD_finishing_time]);
    unsigned count = frame.stage_count, current = frame.stage_entries;
    if (loading) {
        // Loading has its own progress, outside the recipe's numbered stages.
        display_shot_band(canvas, plot, 0, frame.observed_ms, kDisplayHeatLoading, true);
        count = current = 1;
    } else if (count) {
        if (frame.pump_start_ms)
            canvas.fillRect(plot.layout.left, plot.layout.top,
                coffee_chart_x(&plot, frame.pump_start_ms) - plot.layout.left,
                plot.layout.height, kDisplayStages[kDisplayHeatLoading].band);
        // Paint backwards so a stage shorter than a pixel survives at
        // the leading edge of its successor. Touch uses the same rounding.
        for (unsigned i = frame.stage_entries; i-- > 0;) {
            const uint32_t end = i + 1 < frame.stage_entries ? frame.stage_start_ms[i + 1] : frame.stage_end_ms;
            display_shot_band(canvas, plot, frame.pump_start_ms + frame.stage_start_ms[i],
                frame.pump_start_ms + end, i, review ? frame.inspected_stage_plus_one == i + 1 :
                i + 1 == current && !finishing);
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
        const bool preinfusion = isfinite(durations[1]) || (!review && frame.value[COFFEE_DISPLAY_FIELD_preinfusion] == 1);
        count = 1 + preinfusion + finishing;
        current = preinfusion && !isfinite(durations[2]) ? 1 : count;
        uint32_t at = 0;
        for (unsigned i = 0; i < 4; ++i) {
            if (!isfinite(durations[i]) || durations[i] < 0) continue;
            const uint32_t next = at + (uint32_t)(durations[i] * 1000 + .5);
            const unsigned index = !i ? kDisplayHeatLoading : i == 1 ? 0 : i - 2 + preinfusion;
            if (next > at) display_shot_band(canvas, plot, at, next, index,
                review ? frame.inspected_stage_plus_one == i + 1 : index + 1 == current);
            at = next;
        }
    }
    if (review) return;
    const int available = canvas.width() - 16;
    const double fraction = frame.value[COFFEE_DISPLAY_FIELD_stage_fraction];
    for (unsigned i = 0; i < count; ++i) {
        const int left = i * available / count;
        const int width = (i + 1) * available / count - left - 2;
        const bool active = i + 1 == current && (!frame.stage_count || !finishing);
        const bool measured = active && isfinite(fraction);
        const auto &color = kDisplayStages[loading ? kDisplayHeatLoading : i % kDisplayStageColors];
        canvas.fillRect(8 + left, plot.layout.footer_y, width, 8,
                        i < current && !measured && !loading ? color.ink : color.pending);
        if (measured) {
            const int filled = (int)(width * fmax(0, fmin(1, fraction)) + .5);
            if (filled) canvas.fillRect(8 + left, plot.layout.footer_y, filled, 8, color.ink);
        }
        if (active && !loading)
            canvas.fillRect(8 + left, plot.layout.footer_y + 6, width, 2, color.ink);
    }
}

static unsigned display_shot_peak(const uint8_t *bins, unsigned floor, unsigned step) {
    unsigned peak = floor;
    for (unsigned i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i)
        if (bins[i] < 254 && bins[i] > peak) peak = bins[i];
    return (peak + step - 1) / step * step;
}

static inline int display_shot_ceiling(float goal, unsigned peak, unsigned divisor) {
    // Round up after reserving 10% above the objective. Always retain overshoot.
    const double extent = fmax(goal * 11.0 / 10, (double)peak / divisor);
    const int step = extent > 60 ? 5 : extent > 20 ? 2 : 1;
    return step * (int)ceil(fmin(1e9, fmax(1, extent)) / step);
}

static inline uint32_t display_shot_span(const coffee_display_frame_t &frame) {
    const auto &goal = frame.goal;
    const uint32_t deadline = goal.target_ms > goal.exit_ms ? goal.target_ms : goal.exit_ms;
    if (!deadline)
        return frame.observed_ms < 15000 ? 20000 : (frame.observed_ms / 5000 + 2) * 5000;
    const uint64_t end = (uint64_t)frame.pump_start_ms + deadline;
    const uint64_t extent = end > frame.observed_ms ? end : frame.observed_ms;
    const uint32_t step = extent < 10000 ? 500 : extent < 40000 ? 1000 : 5000;
    const uint64_t span = (extent + extent / 10 + step - 1) / step * step;
    return span < UINT32_MAX ? span : UINT32_MAX;
}

static inline unsigned display_shot_temperature(const uint8_t *trace, size_t i) {
    return trace[4 * i] | (trace[4 * i + 1] << 8);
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
    const bool temperature = samples.bins == frame.graph.trace;
    const unsigned value = temperature ? display_shot_temperature(samples.bins, i) : samples.bins[i];
    return {close < frame.observed_ms ? close : frame.observed_ms,
            value < (temperature ? 65534U : 254U) ? (double)value / samples.divisor : NAN, false};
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
    const uint32_t span = review ? frame.observed_ms : display_shot_span(frame);
    if (!span) {
        canvas.drawString("No recording", layout.left, layout.top);
        return;
    }
    const float goal = review ? NAN : frame.goal.value;
    const bool guided = isfinite(goal) && goal > 0;
    const coffee_chart_t chart = {layout, span, frame.pump_start_ms,
        review ? COFFEE_CHART_REVIEW : COFFEE_CHART_BREW, emit, &canvas,
        goal, review ? 0U : frame.goal.target_ms, review ? 0U : frame.goal.exit_ms};
    display_shot_stages(canvas, chart, frame);
    const auto &graph = frame.graph;
    const int pump = coffee_display_profile_pump(&frame);
    if (!review && frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 1) {
        double low = guided ? goal : INFINITY, high = guided ? goal : -INFINITY;
        for (unsigned i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i) {
            const unsigned sample = display_shot_temperature(graph.trace, i);
            if (sample >= 65534) continue;
            low = fmin(low, sample * .1);
            high = fmax(high, sample * .1);
        }
        if (!isfinite(low)) { low = 0; high = 100; }
        const double pad = fmax(1, (high - low) * .1);
        const ShotSamples samples = {frame, graph.trace, 10};
        const coffee_chart_lane_t heat = {(int)floor(low - pad), (int)ceil(high + pad), "C",
            display_shot_series(samples, COFFEE_CHART_READING), nullptr};
        coffee_chart_draw(&chart, &heat, nullptr);
        return;
    }
    if (!review && (pump == COFFEE_PROFILE_PUMP_DRIVE || pump == COFFEE_PROFILE_PUMP_WATER_FLOW)) {
        const bool drive = pump == COFFEE_PROFILE_PUMP_DRIVE;
        const ShotSamples samples = {frame, drive ? graph.pump_trace : graph.inlet_trace, drive ? 1U : 10U};
        const int peak = guided ? display_shot_ceiling(goal,
            display_shot_peak(samples.bins, 0, 1), samples.divisor) :
            drive ? 100 : (int)display_shot_peak(graph.inlet_trace, 60, 20) / 10;
        const coffee_chart_lane_t objective = {0, peak, drive ? "%" : "mL/s",
            display_shot_series(samples, drive ? COFFEE_CHART_PUMP : COFFEE_CHART_READING), nullptr};
        coffee_chart_draw(&chart, &objective, nullptr);
        return;
    }
    const ShotSamples grams = {frame, graph.weight_trace, 2};
    const bool weighing = !review && coffee_display_weight_objective(&frame);
    const int grams_max = weighing && guided ?
        display_shot_ceiling(goal, display_shot_peak(graph.weight_trace, 0, 1), 2) :
        (int)display_shot_peak(graph.weight_trace, 20, 20) / 2;
    const coffee_chart_lane_t weight = {0, grams_max, "g",
        display_shot_series(grams, COFFEE_CHART_WEIGHT), nullptr};
    if (weighing) {
        coffee_chart_draw(&chart, &weight, nullptr);
        return;
    }
    const ShotSamples measured = {frame, graph.pressure_trace, 10};
    const ShotSamples commanded = {frame, graph.target_pressure_trace, 10};
    const auto target = display_shot_series(commanded, COFFEE_CHART_TARGET);
    const unsigned peak = display_shot_peak(graph.pressure_trace, 0, 1);
    const unsigned command = display_shot_peak(graph.target_pressure_trace, peak, 1);
    const int bars = guided ? display_shot_ceiling(goal, command, 10) :
        command <= 100 ? 10 : (int)((command + 19) / 20) * 2;
    const coffee_chart_lane_t pressure = {0, bars,
        "bar", display_shot_series(measured, COFFEE_CHART_READING), &target};
    coffee_chart_draw(&chart, &pressure, review ? &weight : nullptr);
}
#endif
