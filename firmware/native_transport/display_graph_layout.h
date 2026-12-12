#ifndef COFFEE_DISPLAY_GRAPH_LAYOUT_H
#define COFFEE_DISPLAY_GRAPH_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "display_geometry.h"

typedef struct {
    int left;
    int top;
    int width;
    int height;
    int left_axis_x;
    int right_axis_x;
    int upper_axis_y[2];
    int lower_axis_y[2];
    int time_axis_y;
    int footer_y;
    bool pressure_axis;
} coffee_display_graph_layout_t;

/* Review tap coordinates in display_dimensions.review_stage_strip follow
 * the same margins. The review lanes share one time axis and stage strip. */
static inline coffee_display_graph_layout_t coffee_display_shot_layout(
    int width, int height, bool review) {
    const bool landscape = width > height;
    coffee_display_graph_layout_t layout;
    memset(&layout, 0, sizeof(layout));
    layout.left = 52;
    layout.width = width - layout.left - 12;
    layout.top = review ? (landscape ? 104 : 114) : (landscape ? 98 : 136);
    layout.height = height - 52 - layout.top;
    layout.time_axis_y = height - 47;
    layout.footer_y = review ? (landscape ? 86 : 96) : 31;
    return layout;
}

/* A single left scale, with room below the plot for heat and the touch strip. */
static inline coffee_display_graph_layout_t coffee_display_thermal_layout(
    int width, int height) {
    const bool landscape = width > height;
    coffee_display_graph_layout_t layout = coffee_display_shot_layout(width, height, false);
    layout.time_axis_y = height - (landscape ? 49 : 73);
    layout.height = layout.time_axis_y - 19 - layout.top;
    return layout;
}

static inline bool coffee_display_graph_layout_for_canvas(
    uint16_t width, uint16_t height,
    bool pressure_axis,
    coffee_display_graph_layout_t *layout) {
    if (layout == NULL ||
        !((width == COFFEE_DISPLAY_PORTRAIT_WIDTH &&
           height == COFFEE_DISPLAY_PORTRAIT_HEIGHT) ||
          (width == COFFEE_DISPLAY_LANDSCAPE_WIDTH &&
           height == COFFEE_DISPLAY_LANDSCAPE_HEIGHT))) return false;
    const bool landscape = width > height;
    layout->pressure_axis = pressure_axis;
    if (landscape) {
        layout->left = 48;
        layout->top = 158;
        layout->width = 224;
        layout->height = 53;
        layout->left_axis_x = 8;
        layout->right_axis_x = 280;
        layout->upper_axis_y[0] = 155;
        layout->upper_axis_y[1] = 167;
        layout->lower_axis_y[0] = 206;
        layout->lower_axis_y[1] = 218;
        layout->time_axis_y = 220;
        layout->footer_y = 231;
    } else {
        layout->left = 40;
        layout->top = 168;
        layout->width = 148;
        layout->height = 88;
        layout->left_axis_x = 4;
        layout->right_axis_x = 200;
        layout->upper_axis_y[0] = 165;
        layout->upper_axis_y[1] = 177;
        layout->lower_axis_y[0] = 251;
        layout->lower_axis_y[1] = 263;
        layout->time_axis_y = 279;
        layout->footer_y = 302;
    }
    return layout->width > 0 && layout->top + layout->height < height;
}

static inline int coffee_display_pressure_y(uint8_t deci_bar,
                                             int top, int height) {
    const uint8_t display_deci_bar = deci_bar > 120U ? 120U : deci_bar;
    return top + height - (int)display_deci_bar * height / 120;
}

#endif
