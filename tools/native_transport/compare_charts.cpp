// Compare each M5 primitive, including measurements, pixel coordinates,
// dash phase, gap resets and the order in which stage strips overlap.
#include <assert.h>
#include <limits.h>
#include <vector>
#include "ready_graph.h"

#undef COFFEE_DISPLAY_CHART_H
#undef COFFEE_READY_GRAPH_H
namespace original {
#include "original/ready_graph.h"
#include "original/display_shot_plot.hpp"
}

static uint32_t seed = 0x7d12bc43;
static unsigned pick(unsigned bound) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed % bound;
}

using Mark = coffee_chart_mark_t;
struct Capture {
    int w, unit;
    std::vector<Mark> calls;
    int width() const { return w; }
    int height() const { return 560 - w; }

    int push(unsigned kind, int x, int y, int x2, int y2, uint16_t color, const char *text) {
        Mark mark = {};
        mark.op = kind;
        mark.x = x;
        mark.y = y;
        mark.x2 = x2;
        mark.y2 = y2;
        mark.color = color;
        if (text) {
            assert(strlen(text) < sizeof(mark.text));
            strcpy(mark.text, text);
        }
        calls.push_back(mark);
        return kind == COFFEE_CHART_MEASURE ? int(strlen(text)) * unit : 0;
    }
    void fillRect(int x, int y, int dx, int dy, uint16_t color) {
        push(COFFEE_CHART_RECT, x, y, dx, dy, color, nullptr);
    }
    void drawString(const char *text, int x, int y) {
        push(COFFEE_CHART_TEXT, x, y, 0, 0, 0, text);
    }
};

static int before(void *c, unsigned kind, int x, int y, int x2, int y2, uint16_t ink, const char *s) {
    return static_cast<Capture *>(c)->push(kind, x, y, x2, y2, ink, s);
}

static int after(void *c, const Mark *m) {
    return before(c, m->op, m->x, m->y, m->x2, m->y2, m->color, m->text);
}

static size_t compare(unsigned trial, const Capture &a, const Capture &b) {
    const auto &x = a.calls, &y = b.calls;
    for (size_t j = 0; j < x.size() && j < y.size(); ++j) {
        if (memcmp(&x[j], &y[j], offsetof(Mark, text) + sizeof(x[j].text))) {
            fprintf(stderr, "case %u mark %zu (%zu vs %zu calls)\n", trial, j, x.size(), y.size());
            for (auto *m : {&x[j], &y[j]})
                fprintf(stderr, "op %u (%d,%d) (%d,%d) %x '%s'\n", m->op,
                        m->x, m->y, m->x2, m->y2, m->color, m->text);
            assert(false);
        }
    }
    assert(x.size() == y.size());
    return x.size();
}

int main() {
    size_t marks = 0;
    for (unsigned i = 0; i < 2048; ++i) {
        Capture a = {i % 2 ? 240 : 320, 4 + int(pick(7)), {}}, b = a;
        coffee_canvas_t surface = {&b, after, nullptr, uint16_t(a.width()), uint16_t(a.height())};
        coffee_display_frame_t frame = {};
        const bool live = i % 7 != 0;
        frame.view = live ? COFFEE_DISPLAY_BREW : COFFEE_DISPLAY_RESULT;
        frame.pump_start_ms = pick(10000);
        frame.observed_ms = i % 199 == 0 ? 0 : pick(90000);
        frame.span_ms = frame.observed_ms + pick(30000);
        frame.goal.value = pick(3) ? pick(10000) * .01f : NAN;
        frame.goal.target_ms = pick(3) ? pick(60000) : 0;
        frame.goal.exit_ms = pick(2) ? pick(30000) : 0;
        for (auto &v : frame.value) v = NAN;
#define FIELD(name) frame.value[COFFEE_DISPLAY_FIELD_##name]
        FIELD(profile_pump) = pick(6) - 1.;
        FIELD(preheat_time) = pick(3) ? 5 : NAN;
        FIELD(preinfusion_time) = pick(2) ? 6.3 : NAN;
        FIELD(brewing_time) = pick(5) ? 12 : NAN;
        FIELD(finishing_time) = pick(2) ? 1 : NAN;
        FIELD(total_time) = pick(5) ? 23.8 : NAN;
        FIELD(shot_loading) = live && pick(7) == 0;
        FIELD(output) = pick(2) ? 36 : 0;
        FIELD(stage_fraction) = pick(3) ? pick(128) * .01 : NAN;
        if (pick(2)) {
            frame.stage_count = pick(8) + 1;
            frame.stage_entries = pick(frame.stage_count + 1);
            frame.inspected_stage_plus_one = pick(frame.stage_count + 1);
            for (unsigned j = 0; j < frame.stage_entries; ++j) {
                frame.stage_start_ms[j] = frame.stage_end_ms;
                frame.stage_end_ms += pick(3) ? pick(8000) : 1;
            }
        }
        for (auto &byte : frame.graph.trace) byte = pick(256);
        for (auto *series : {frame.graph.pump_trace, frame.graph.inlet_trace,
                            frame.graph.weight_trace, frame.graph.pressure_trace,
                            frame.graph.target_pressure_trace})
            for (unsigned j = 0; j < COFFEE_DISPLAY_UI_GRAPH_BINS; ++j)
                series[j] = pick(4) ? pick(155) : 254 + pick(2);
        before(&a, COFFEE_CHART_FONT, 0, 0, 0, 0, 0, "DejaVu12");
        before(&a, COFFEE_CHART_COLOR, 0, 0, 0, 0, kDisplayMuted, nullptr);
        original::display_shot_plot(a, frame, before);
        coffee_display_chart(&surface, &frame, live ? &frame.goal : nullptr, nullptr);
        marks += compare(i, a, b);

        a.calls.clear();
        b.calls.clear();
        double v[60], h[60];
        uint64_t times[60], now = 0;
        for (unsigned j = 0; j < 60; ++j) {
            v[j] = pick(6) ? pick(10000) * .01 - 15 : NAN;
            h[j] = pick(5) ? pick(101) : NAN;
            times[j] = now += 500000 + pick(1750000);
        }
        uint16_t n = pick(5) ? pick(61) : 0, m = pick(4) ? pick(61) : 0;
        coffee_chart_readings_t data = {
            pick(3) ? 92.5 : NAN, 0, v, h, pick(2) ? times : nullptr,
            nullptr, n, m, false, m != 0};
        data.temperature_axis = n || isfinite(data.target);
        auto chart = original::coffee_thermal_chart(a.width(), a.height(),
            data.temperature_axis, data.heat_axis, before, &a);
        original::coffee_temperature_graph_emit(&chart, v, n, h, m, data.target, data.timestamps);
        coffee_display_chart(&surface, nullptr, nullptr, &data);
        marks += compare(i, a, b);
    }
    printf("PASS display charts, %zu primitive calls across 4096 plots\n", marks);
}
