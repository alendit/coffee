// Compare each M5 primitive, including measurements, pixel coordinates,
// dash phase, gap resets and the order in which stage strips overlap.
#include <assert.h>
#include <limits.h>
#include <vector>
#include <string>
#include <tuple>
#include "ota_transaction.h"
#include "display_bindings.hpp"
#include "ready_graph.h"

#undef COFFEE_DISPLAY_CHART_H
#undef COFFEE_READY_GRAPH_H
namespace original {
#include "original_objectives.h"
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
        if (kind == COFFEE_CHART_FACE) unit = x ? x / 2 + 1 : 6;
        calls.push_back(mark);
        return kind == COFFEE_CHART_MEASURE ? int(strlen(text)) * unit : 0;
    }
    void fillCircle(int x, int y, int radius, uint16_t color) {
        push(COFFEE_CHART_DOT, x, y, radius, 0, color, nullptr);
    }
    void fillRect(int x, int y, int dx, int dy, uint16_t color) {
        push(COFFEE_CHART_RECT, x, y, dx, dy, color, nullptr);
    }
    void drawString(const char *text, int x, int y) {
        push(COFFEE_CHART_TEXT, x, y, 0, 0, 0, text);
    }
    void drawRightString(const char *text, int x, int y) {
        push(COFFEE_CHART_TEXT_RIGHT, x, y, 0, 0, 0, text);
    }
    void drawLine(int x, int y, int x2, int y2, uint16_t color) {
        push(COFFEE_CHART_LINE, x, y, x2, y2, color, nullptr);
    }
    void drawSmoothLine(int x, int y, int x2, int y2, uint16_t color) {
        push(COFFEE_CHART_SMOOTH, x, y, x2, y2, color, nullptr);
    }
    void drawPixel(int x, int y, uint16_t color) {
        push(COFFEE_CHART_PIXEL, x, y, 0, 0, color, nullptr);
    }
    void setTextColor(uint16_t color, uint16_t background) {
        assert(background == kDisplayBackground);
        push(COFFEE_CHART_COLOR, 0, 0, 0, 0, color, nullptr);
    }
    void setFont(const int *size) {
        push(COFFEE_CHART_FACE, *size, 0, 0, 0, 0, nullptr);
    }
    int textWidth(const char *text) {
        return push(COFFEE_CHART_MEASURE, 0, 0, 0, 0, 0, text);
    }
};

extern "C" const char coffee_firmware_version[] = "20261204091532";
namespace original {
using M5Canvas = Capture;
namespace fonts {
static const int Font0 = 0, DejaVu9 = 9, DejaVu12 = 12, DejaVu18 = 18, DejaVu24 = 24, DejaVu40 = 40;
}
#undef COFFEE_DISPLAY_BINDINGS_HPP
#include "original_bindings.hpp"
#include "original/pages.hpp"
#include "original/plot.hpp"
}

static int before(void *c, unsigned kind, int x, int y, int x2, int y2, uint16_t ink, const char *s) {
    return static_cast<Capture *>(c)->push(kind, x, y, x2, y2, ink, s);
}

static int after(void *c, const Mark *m, const char *caption) {
    assert(!caption);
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

static size_t pages() {
    size_t marks = 0;
    for (unsigned i = 0; i < 2048; ++i) {
        Capture a = {i % 2 ? 240 : 320, 4 + int(pick(7)), {}}, b = a;
        coffee_canvas_t surface = {&b, after, nullptr, uint16_t(a.width()), uint16_t(a.height())};
        static const coffee_display_model_t model = {};
        coffee_display_frame_t frame = {};
        DisplayPass pass = {};
        pass.frame = &frame;
        pass.model = &model;
        pass.paint = true;
        strcpy(pass.firmware, coffee_firmware_version);
        pass.count = 1;
        coffee_display_ui_command_t command = {};
        pass.commands = &command;
        coffee_display_cursor_t cursor = {};
        DisplayCoefficient words = {};
        if (i % 5 == 0) {
            frame.view = COFFEE_DISPLAY_PLAN;
            pass.plan = &frame.plan;
            command.opcode = COFFEE_DISPLAY_UI_PLAN;
            strcpy(frame.recipe_name, "Café lungo torréfié");
            frame.value[COFFEE_DISPLAY_FIELD_staged] = pick(2);
            auto &p = frame.plan;
            if (pick(2)) strcpy(p.heading, "Pressure controlled");
            p.page = 3;
            p.count = 12;
            p.row_count = pick(8);
            for (auto &row : p.rows) {
                strcpy(row[0], "Long stage café crème");
                strcpy(row[1], "35.5 g / 30.0 s");
            }
            original::display_plan(a, frame);
        } else if (i % 5 < 3) {
            bool standby = i % 5 == 1;
            frame.view = standby ? COFFEE_DISPLAY_STANDBY : COFFEE_DISPLAY_STATISTICS;
            pass.statistics = &frame.statistics;
            auto &s = frame.statistics;
            command.opcode = COFFEE_DISPLAY_UI_STATISTICS;
            s.loaded = standby || pick(4) != 0;
            s.day_count = pick(32);
            s.week_count = pick(7);
            for (auto &v : s.day_counts) v = pick(123);
            for (auto &v : s.week_counts) v = pick(2345);
            for (auto &label : s.week_labels) strcpy(label, "23-29");
            strcpy(s.today_count, pick(2) ? "1" : "1147");
            strcpy(s.month_count, "123456");
            strcpy(s.today_dose, "24.5 g");
            strcpy(s.month_dose, "1,235.55 kg");
            strcpy(s.date_label, "Dec 16");
            strcpy(s.month_name, "December");
            strcpy(s.month_label, "Dec 2026");
            strcpy(s.status, "Waiting for storage device");
            strcpy(s.coverage_note, "No earlier recorded shots");
            if (standby) original::display_statistics_summary(a, frame);
            else original::display_statistics(a, frame);
        } else {
            const unsigned labels[] = {
#define TEXT_FIELD(name) COFFEE_DISPLAY_FIELD_##name
                TEXT_FIELD(firmware), TEXT_FIELD(thermal_reading), TEXT_FIELD(thermal_warning),
                TEXT_FIELD(recipe_name), TEXT_FIELD(stage_caption), TEXT_FIELD(shot_target),
                TEXT_FIELD(shot_warning), TEXT_FIELD(timestamp), TEXT_FIELD(objective_reading),
                TEXT_FIELD(yield_g), TEXT_FIELD(review_stop),
#undef TEXT_FIELD
            };
            frame.view = COFFEE_DISPLAY_BREW;
            pass.goal = &frame.goal;
            command.opcode = pick(2) ? COFFEE_DISPLAY_UI_TEXT_RIGHT : COFFEE_DISPLAY_UI_TEXT;
            command.binding = labels[pick(sizeof(labels) / sizeof(*labels))];
            frame.value[COFFEE_DISPLAY_FIELD_shot_page] = 1;
            frame.value[COFFEE_DISPLAY_FIELD_yield_g] = 214.85;
            frame.value[COFFEE_DISPLAY_FIELD_temperature] = 123.25;
            frame.value[COFFEE_DISPLAY_FIELD_profile_pump] = pick(5);
            frame.value[COFFEE_DISPLAY_FIELD_navigation] = pick(2);
            frame.value[COFFEE_DISPLAY_FIELD_preinfusion_fault] = 3;
            frame.value[COFFEE_DISPLAY_FIELD_finishing_time] = NAN;
            frame.stage_entries = 4;
            frame.goal.value = 123.5;
            frame.goal.exit_ms = 114000;
            command.args[0] = 180;
            command.args[1] = 134;
            strcpy(frame.recipe_name, "Café lungo torréfié");
            strcpy(frame.timestamp, "Château d'Ô 10:17:45");
            strcpy(command.payload.text, command.binding == COFFEE_DISPLAY_FIELD_yield_g ? "%.1f g" :
                command.binding == COFFEE_DISPLAY_FIELD_firmware ? "v%s" : "%s");
            auto resolved = command;
            original::display_resolve_command(resolved, frame);
            original::display_panel_text(a, command.binding, resolved, frame);
        }
        assert(coffee_display_next(&pass, &cursor, &words) == DisplayAction::Paint);
        coffee_display_paint(&surface, &pass, &cursor, nullptr);
        marks += compare(i, a, b);
    }
    return marks;
}

// Compare every measurement as well as the visible marks. During boot
// confirmation the same upload state displays different journal phases.
namespace overlay {
using Event = std::tuple<unsigned, int, int, int, int, uint16_t, std::string>;
namespace fonts {
static const int DejaVu9 = 9, DejaVu12 = 12, DejaVu18 = 18;
}
struct M5Canvas {
    int w, unit;
    std::vector<Event> calls;
    int width() const { return w; }
    void fillSprite(uint16_t c) { calls.emplace_back(COFFEE_CHART_CLEAR,0,0,0,0,c,""); }
    void setTextWrap(bool enabled) { assert(!enabled); }
    void setFont(const int *face) {
        calls.emplace_back(COFFEE_CHART_FACE,*face,0,0,0,0,"");
    }
    void setTextColor(uint16_t fg, uint16_t bg) {
        assert(bg == kDisplayBackground);
        calls.emplace_back(COFFEE_CHART_COLOR,0,0,0,0,fg,"");
    }
    int textWidth(const char *text) {
        calls.emplace_back(COFFEE_CHART_MEASURE,0,0,0,0,0,text);
        return unit * strlen(text);
    }
    void drawString(const char *text, int x, int y) {
        calls.emplace_back(COFFEE_CHART_TEXT,x,y,0,0,0,text);
    }
    void drawRect(int x, int y, int dx, int dy, uint16_t c) {
        calls.emplace_back(COFFEE_CHART_OUTLINE,x,y,dx,dy,c,"");
    }
    void fillRect(int x, int y, int dx, int dy, uint16_t c) {
        calls.emplace_back(COFFEE_CHART_RECT,x,y,dx,dy,c,"");
    }
};
#include "original/ota_display.h"
#include "original/update.hpp"
extern "C" void coffee_test_overlay(coffee_canvas_t *, const coffee_ota_upload_status_t *);
static int emit(void *ctx, const Mark *m, const char *caption) {
    auto &canvas = *static_cast<M5Canvas *>(ctx);
    const char *text = caption ? caption : m->text;
    if (m->op == COFFEE_CHART_MEASURE) return canvas.textWidth(text);
    canvas.calls.emplace_back(m->op,m->x,m->y,m->x2,m->y2,m->color,text);
    return 0;
}
static size_t compare() {
    size_t count = 0;
    for (unsigned i = 0; i < 10 * 13 * 2 * 2 * 5; ++i) {
        M5Canvas a = {i % 2 ? 240 : 320, 3 + int(pick(13)), {}}, b = a;
        coffee_canvas_t surface = {&b, emit, nullptr, uint16_t(a.width()), uint16_t(560 - a.width())};
        coffee_ota_upload_status_t s = {};
        s.state = (i / 4) % 10;
        s.journal_phase = (i / 40) % 13;
        s.size_bytes = (i / 520) ? pick(UINT32_MAX) : 0;
        s.received_bytes = pick(UINT32_MAX);
        if (i & 2) {
            for (size_t j = 0; j < sizeof(s.error)-1; ++j)
                s.error[j] = pick(11) ? 'a' + pick(26) : (pick(4) ? ' ' : '\n');
        }
        auto view = coffee_ota_display::make_view(s.state,s.journal_phase,s.error,s.received_bytes,s.size_bytes);
        if (view.visible) display_ota_overlay(a,s,view);
        coffee_test_overlay(&surface,&s);
        if (a.calls != b.calls) {
            fprintf(stderr, "overlay %u, %zu vs %zu calls\n", i, a.calls.size(), b.calls.size());
            assert(false);
        }
        count += a.calls.size();
    }
    return count;
}
}

static size_t tasks() {
    size_t marks = 0;
    for (unsigned i = 0; i < 2048; ++i) {
        Capture a = {i % 2 ? 240 : 320, 6, {}}, b = a;
        coffee_canvas_t surface = {&b, after, nullptr, uint16_t(a.width()), uint16_t(a.height())};
        coffee_display_ui_graph_t graph = {};
        for (size_t j = 0; j < COFFEE_DISPLAY_UI_GRAPH_BINS; ++j) {
            uint16_t temp = pick(4) ? pick(1501) : 65535 - pick(2);
            graph.trace[j*4] = temp;
            graph.trace[j*4+1] = temp >> 8;
            graph.trace[j*4+2] = pick(3) ? pick(101) : 254 + pick(2);
            graph.trace[j*4+3] = pick(6) ? 254 + pick(2) : pick(251);
            graph.pressure_trace[j] = pick(3) ? pick(161) : 254 + pick(2);
            graph.pump_trace[j] = pick(3) ? pick(101) : 254 + pick(2);
        }
        coffee_display_ui_command_t command = {};
        command.opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
        command.args[0] = (i / 2) % 32;
        command.args[1] = pick(2) ? pick(1501) : INT16_MIN;
        uint32_t span = i % 23 ? pick(450000) + 100 : UINT32_MAX;
        uint32_t observed = pick(10) ? pick(500000) : 0;
        uint32_t bloom[] = {pick(25000), 25000 + pick(45000)};
        uint32_t pump = pick(75000);
        memcpy(command.args + 2, &span, 4);
        memcpy(command.args + 4, &observed, 4);
        memcpy(command.payload.graph_args, bloom, 8);
        command.payload.graph_args[4] = pick(2);
        memcpy(command.payload.graph_args + 5, &pump, 4);
        command.payload.graph_args[7] = pick(2);
        original::display_ui_draw_task_graph(a, command, graph);
        static const coffee_display_frame_t frame = {};
        static const coffee_display_model_t model = {};
        DisplayPass pass = {};
        pass.frame = &frame;
        pass.model = &model;
        pass.commands = &command;
        pass.count = 1;
        pass.paint = true;
        pass.graph = &graph;
        coffee_display_cursor_t cursor = {};
        DisplayCoefficient words = {};
        assert(coffee_display_next(&pass, &cursor, &words) == DisplayAction::Paint);
        coffee_display_paint(&surface, &pass, &cursor, nullptr);
        marks += compare(i, a, b);
    }
    return marks;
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
        static const coffee_display_model_t model = {};
        DisplayPass pass = {};
        pass.frame = &frame;
        pass.model = &model;
        pass.goal = live ? &frame.goal : nullptr;
        coffee_display_cursor_t cursor = {};
        cursor.command.opcode = COFFEE_DISPLAY_UI_LIVE_GRAPH;
        coffee_display_paint(&surface, &pass, &cursor, nullptr);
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
        coffee_display_paint(&surface, nullptr, nullptr, &data);
        marks += compare(i, a, b);
    }
    printf("PASS panel pages, %zu primitive calls across 2048 layouts\n", pages());
    printf("PASS task graphs, %zu primitive calls across 2048 plots\n", tasks());
    printf("PASS firmware overlay, %zu calls across 2600 views\n", overlay::compare());
    printf("PASS display charts, %zu primitive calls across 4096 plots\n", marks);
}
