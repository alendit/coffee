#ifndef COFFEE_DISPLAY_SHOT_PLOT_HPP
#define COFFEE_DISPLAY_SHOT_PLOT_HPP

#include "display_model.h"
#include "display_palette.h"

// Times here are relative to the recording request. Only the tick labels
// subtract pump start. Stage starts are supplied in shot-clock milliseconds.
struct ShotPlot {
    coffee_display_graph_layout_t layout;
    uint32_t span;
    bool review;

    int x(uint32_t ms) const {
        if (ms >= span) return layout.left + layout.width;
        return layout.left + (int)(((uint64_t)ms * layout.width + span / 2) / span);
    }
};

template <typename Canvas>
static void display_shot_band(Canvas &canvas, const ShotPlot &plot, uint32_t start,
        uint32_t end, unsigned index, bool selected, bool outside = false) {
    const auto &layout = plot.layout;
    if (start >= plot.span || end < start) return;
    const int left = plot.x(start);
    const int width = plot.x(end) - left;
    const uint16_t background = selected ? kDisplayStageSelected : outside ? kDisplayBackground :
        index % 2 ? kDisplayStageAlternate : kDisplayStage;
    canvas.fillRect(left, layout.top, width > 0 ? width : 1, layout.height, background);
    if (plot.review)
        canvas.fillRect(left, layout.footer_y, width > 2 ? width - 2 : 1, 8,
                        selected ? kDisplayBlue : outside ? kDisplayPending :
                        width < 3 ? kDisplayText : kDisplayAccent);
}

template <typename Canvas>
static void display_shot_stages(Canvas &canvas, const ShotPlot &plot, const coffee_display_frame_t &frame) {
    unsigned count = frame.stage_count, current = frame.stage_entries;
    if (count) {
        // Paint backwards so a stage shorter than a pixel survives at
        // the leading edge of its successor. Touch uses the same rounding.
        for (unsigned i = frame.stage_entries; i-- > 0;) {
            const uint32_t end = i + 1 < frame.stage_entries ? frame.stage_start_ms[i + 1] : frame.stage_end_ms;
            display_shot_band(canvas, plot, frame.pump_start_ms + frame.stage_start_ms[i],
                frame.pump_start_ms + end, i, plot.review ? frame.inspected_stage_plus_one == i + 1 :
                i + 1 == current && !isfinite(frame.value[COFFEE_DISPLAY_FIELD_finishing_time]));
        }
        if (plot.review) {
            const double seconds = frame.value[COFFEE_DISPLAY_FIELD_total_time];
            const int last = plot.x(frame.pump_start_ms + frame.stage_end_ms);
            const int end = isfinite(seconds) && seconds >= 0 ?
                plot.x(frame.pump_start_ms + (uint32_t)(seconds * 1000 + .5)) : plot.x(plot.span);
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
    if (plot.review) return;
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

template <typename Canvas>
static void display_shot_trace(Canvas &canvas, const ShotPlot &plot,
        const coffee_display_frame_t &frame, const uint8_t *bins, int top, int height,
        unsigned maximum, uint16_t color, bool dashed = false) {
    int previous_x = -1, previous_y = 0;
    bool any = false;
    for (unsigned i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i) {
        const uint32_t at = (uint64_t)i * frame.span_ms / (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
        if (at > plot.span || at > frame.observed_ms) break;
        if (bins[i] >= 254) {
            previous_x = -1;
            continue;
        }
        any = true;
        // Each bin holds the last observation in that interval.
        const uint32_t close = (uint64_t)(i + 1) * frame.span_ms / (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
        const int x = plot.x(close < frame.observed_ms ? close : frame.observed_ms);
        const int y = top + height - (int)((bins[i] * height + maximum / 2) / maximum);
        if (previous_x < 0) canvas.fillCircle(x, y, 1, color);
        else if (dashed) {
            if (i % 2) canvas.drawLine(previous_x, previous_y, x, y, color);
        } else {
            if (bins == frame.graph.pump_trace) {
                canvas.drawLine(previous_x, previous_y, x, previous_y, color);
                previous_x = x;
            }
            canvas.drawLine(previous_x, previous_y, x, y, color);
            canvas.drawLine(previous_x, previous_y - 1, x, y - 1, color);
        }
        previous_x = x;
        previous_y = y;
    }
    if (dashed) return;
    if (!any) canvas.drawString("Unavailable", plot.layout.left + 8, top + height / 2 - 5);
    else if (!plot.review && previous_x >= 0) canvas.fillCircle(previous_x, previous_y, 3, color);
}

template <typename Canvas>
static void display_shot_lane(Canvas &canvas, const ShotPlot &plot,
        const coffee_display_frame_t &frame, int top, int height, const uint8_t *bins,
        unsigned maximum, unsigned divisor, const char *unit, uint16_t color) {
    const auto &layout = plot.layout;
    const unsigned steps = plot.review ? 2 : 4;
    char label[16];
    for (unsigned i = 0; i <= steps; ++i) {
        const int y = top + i * height / steps;
        canvas.drawLine(layout.left, y, layout.left + layout.width, y, kDisplayGrid);
        if (i == 0) {
            snprintf(label, sizeof(label), "%u%s", maximum / divisor, unit);
            if (canvas.textWidth(label) > layout.left - 9) {
                snprintf(label, sizeof(label), "%u", maximum / divisor);
                canvas.drawRightString(unit, layout.left - 6, y + 8);
            }
            canvas.drawRightString(label, layout.left - 6, y - 6);
        } else if (i == steps || (!plot.review && i == steps / 2)) {
            snprintf(label, sizeof(label), "%u", maximum * (steps - i) / (steps * divisor));
            canvas.drawRightString(label, layout.left - 6, y - 6);
        }
    }
    if (bins == frame.graph.pressure_trace)
        display_shot_trace(canvas, plot, frame, frame.graph.target_pressure_trace, top, height,
                           maximum, kDisplayTarget, true);
    display_shot_trace(canvas, plot, frame, bins, top, height, maximum, color);
}

template <typename Canvas>
static void display_shot_plot(Canvas &canvas, const coffee_display_frame_t &frame) {
    const bool review = frame.view != COFFEE_DISPLAY_BREW;
    if (review && frame.value[COFFEE_DISPLAY_FIELD_review_details] == 1) return;
    const auto layout = coffee_display_shot_layout(canvas.width(), canvas.height(), review);
    // Expand the live window in five-second steps, retaining some space
    // ahead of the most recent sample. History fills the observed width.
    const uint32_t span = review ? frame.observed_ms :
        frame.observed_ms < 15000 ? 20000 : (frame.observed_ms / 5000 + 2) * 5000;
    if (!span) {
        canvas.drawString("No recording", layout.left, layout.top);
        return;
    }
    const ShotPlot plot = {layout, span, review};
    display_shot_stages(canvas, plot, frame);
    canvas.setTextColor(review ? kDisplayMuted : kDisplayText, kDisplayBackground);
    const uint32_t step = ((span - 1) / (canvas.width() > 240 ? 30000 : 20000) + 1) * 5000;
    char label[16];
    int right = 0;
    for (uint32_t at = frame.pump_start_ms; at <= span; at += step) {
        const int x = plot.x(at);
        canvas.drawLine(x, layout.top, x, layout.top + layout.height, kDisplayGrid);
        snprintf(label, sizeof(label), "%us", (unsigned)((at - frame.pump_start_ms) / 1000));
        const int w = canvas.textWidth(label);
        const int left = x + w / 2 < canvas.width() - 3 ? x - w / 2 : canvas.width() - 3 - w;
        if (left >= right + 5) {
            canvas.drawString(label, left, layout.time_axis_y);
            right = left + w;
        }
    }
    const int height = review ? (layout.height - 15) / 2 : layout.height;
    const auto &graph = frame.graph;
    const int pump = coffee_display_profile_pump(&frame);
    if (!review && pump == COFFEE_PROFILE_PUMP_DRIVE) {
        display_shot_lane(canvas, plot, frame, layout.top, height, graph.pump_trace, 100, 1, "%", kDisplayPump);
    } else if (!review && pump == COFFEE_PROFILE_PUMP_WATER_FLOW) {
        const unsigned peak = display_shot_peak(graph.inlet_trace, 60, 20);
        display_shot_lane(canvas, plot, frame, layout.top, height, graph.inlet_trace, peak, 10, "mL/s", kDisplayBlue);
    } else if (review || pump != COFFEE_PROFILE_PUMP_TIME) {
        const unsigned peak = display_shot_peak(graph.pressure_trace, 100, 20);
        display_shot_lane(canvas, plot, frame, layout.top, height, graph.pressure_trace,
            display_shot_peak(graph.target_pressure_trace, peak, 20), 10, "bar", kDisplayBlue);
    }
    if (review || pump == COFFEE_PROFILE_PUMP_TIME) {
        const int top = review ? layout.top + height + 15 : layout.top;
        const unsigned maximum = display_shot_peak(graph.weight_trace, 20, 20);
        display_shot_lane(canvas, plot, frame, top, height, graph.weight_trace, maximum, 2, "g", kDisplayWeight);
    }
}
#endif
