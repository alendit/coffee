#ifndef COFFEE_READY_GRAPH_H
#define COFFEE_READY_GRAPH_H

#include "display_chart.h"

static inline void coffee_graph_preview_batch(coffee_chart_preview_t *batch,
        uint16_t width, uint16_t height, const coffee_chart_readings_t *data) {
    coffee_canvas_t canvas = {
        NULL,
#ifndef ESP_PLATFORM
        NULL,
#endif
        batch, width, height,
    };
    batch->total = 0;
    coffee_display_paint(&canvas, NULL, NULL, data);
}
#endif
