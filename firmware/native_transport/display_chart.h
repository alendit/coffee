#ifndef COFFEE_DISPLAY_CHART_H
#define COFFEE_DISPLAY_CHART_H

#include "display_graph_layout.h"
#include "display_model.h"
#include "display_palette.h"

enum {
    COFFEE_CHART_LINE, COFFEE_CHART_DOT, COFFEE_CHART_FONT, COFFEE_CHART_COLOR,
    COFFEE_CHART_TEXT, COFFEE_CHART_TEXT_RIGHT, COFFEE_CHART_MEASURE, COFFEE_CHART_RECT,
    COFFEE_CHART_FACE, COFFEE_CHART_PIXEL, COFFEE_CHART_SMOOTH,
    COFFEE_CHART_CLEAR, COFFEE_CHART_OUTLINE,
};

// The panel borrows one mark at a time. Previews ask for copied batches so
// Python allocation, GC and exceptions never interrupt a Rust borrow.
typedef struct {
    int16_t x, y, x2, y2;
    uint16_t color;
    uint8_t op;
    char text[COFFEE_DISPLAY_UI_TEXT_BYTES];
} coffee_chart_mark_t;

enum { COFFEE_PREVIEW_BATCH = 32 };
typedef struct {
    uint32_t offset, total;
    coffee_chart_mark_t commands[COFFEE_PREVIEW_BATCH];
} coffee_chart_preview_t;

typedef struct {
    void *context;
#ifndef ESP_PLATFORM
    int (*emit)(void *, const coffee_chart_mark_t *, const char *);
#endif
    coffee_chart_preview_t *preview;
    uint16_t width, height;
} coffee_canvas_t;

typedef struct {
    double target;
    uint64_t now;
    const double *temperatures, *heaters;
    const uint64_t *timestamps;
    const coffee_display_model_t *windows;
    uint16_t temperature_count, heater_count;
    bool temperature_axis, heat_axis;
} coffee_chart_readings_t;

#ifdef __cplusplus
extern "C" {
#endif
struct DisplayPass;
void coffee_display_paint(coffee_canvas_t *, const struct DisplayPass *,
                          const coffee_display_cursor_t *, const coffee_chart_readings_t *);
#ifdef __cplusplus
}
#endif
#endif
