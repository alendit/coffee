#ifndef COFFEE_DISPLAY_SHOT_PLOT_HPP
#define COFFEE_DISPLAY_SHOT_PLOT_HPP

#include "display_model.h"

// Each sampled channel owns its missing bins. Both history lanes share x.
template <typename Canvas>
static void display_shot_lane(Canvas &canvas, const uint8_t *bins,
        const coffee_display_graph_layout_t &layout, int top, int height,
        unsigned maximum, uint16_t color) {
    int previous_x = -1, previous_y = 0;
    for (unsigned i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i) {
        if (bins[i] >= 254) {
            previous_x = -1;
            continue;
        }
        const int x = layout.left + i * layout.width / (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
        const int y = top + height - (int)(bins[i] * height / maximum);
        if (previous_x < 0) canvas.fillCircle(x, y, 1, color);
        else canvas.drawLine(previous_x, previous_y, x, y, color);
        previous_x = x;
        previous_y = y;
    }
}

template <typename Canvas>
static void display_shot_plot(Canvas &canvas, const coffee_display_frame_t &frame,
        const coffee_display_graph_layout_t &layout) {
    const bool review = frame.view != COFFEE_DISPLAY_BREW;
    const int height = review ? (layout.height - 5) / 2 : layout.height;
    const auto &graph = frame.graph;
    const int pump = isfinite(frame.value[COFFEE_DISPLAY_FIELD_profile_pump]) ?
        (int)frame.value[COFFEE_DISPLAY_FIELD_profile_pump] : COFFEE_PROFILE_PUMP_OFF;
    const uint8_t *series = graph.pressure_trace;
    unsigned maximum = 160;
    const char *unit = "bar";
    if (!review && pump == COFFEE_PROFILE_PUMP_DRIVE) {
        series = graph.pump_trace; maximum = 100; unit = "%";
    } else if (!review && pump == COFFEE_PROFILE_PUMP_WATER_FLOW) {
        series = graph.inlet_trace; maximum = 253; unit = "mL/s";
    }
    if (review || pump != COFFEE_PROFILE_PUMP_TIME) {
        canvas.drawString(unit, 4, layout.top);
        display_shot_lane(canvas, series, layout, layout.top, height, maximum, 0x251f);
    }
    if (review || pump == COFFEE_PROFILE_PUMP_TIME) {
        unsigned peak = 20;
        for (auto sample : graph.weight_trace)
            if (sample < 254 && sample > peak) peak = sample;
        const int top = review ? layout.top + height + 5 : layout.top;
        canvas.drawString("g", 4, top);
        display_shot_lane(canvas, graph.weight_trace, layout, top, height, peak, 0x66d7);
    }
    char end[16];
    snprintf(end, sizeof(end), "%.1fs", frame.span_ms / 1000.0);
    canvas.drawString("0", layout.left, layout.time_axis_y);
    canvas.drawString(end, layout.left + layout.width - canvas.textWidth(end), layout.time_axis_y);
}
#endif
