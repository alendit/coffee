#include "display_geometry.h"
#include "display_graph_layout.h"

#include <assert.h>

int main() {
    assert(COFFEE_DISPLAY_DEFAULT_ROTATION == 1U);
    static const uint16_t expected[][2] = {
        {240, 320}, {320, 240}, {240, 320}, {320, 240},
    };
    for (uint8_t rotation = 0; rotation < COFFEE_DISPLAY_ROTATION_COUNT;
         ++rotation) {
        coffee_display_geometry_t geometry = {};
        assert(coffee_display_geometry_for_rotation(rotation, &geometry));
        assert(geometry.rotation == rotation);
        assert(geometry.width == expected[rotation][0]);
        assert(geometry.height == expected[rotation][1]);
        assert(coffee_display_geometry_valid(&geometry));
        assert((uint32_t)geometry.width * geometry.height ==
               COFFEE_DISPLAY_MAX_PIXELS);
        coffee_display_graph_layout_t graph = {};
        assert(coffee_display_graph_layout_for_canvas(
            geometry.width, geometry.height, false, &graph));
        assert(graph.left == (rotation % 2 ? 48 : 40));
        assert(graph.top == (rotation % 2 ? 158 : 168));
        assert(graph.width == (rotation % 2 ? 224 : 148));
        assert(graph.height == (rotation % 2 ? 53 : 88));
        assert(graph.left_axis_x == (rotation % 2 ? 8 : 4));
        assert(graph.right_axis_x == (rotation % 2 ? 280 : 200));
        assert(graph.upper_axis_y[0] == (rotation % 2 ? 155 : 165));
        assert(graph.upper_axis_y[1] == (rotation % 2 ? 167 : 177));
        assert(graph.lower_axis_y[0] == (rotation % 2 ? 206 : 251));
        assert(graph.lower_axis_y[1] == (rotation % 2 ? 218 : 263));
        assert(graph.time_axis_y == (rotation % 2 ? 220 : 279));
        assert(graph.footer_y == (rotation % 2 ? 231 : 302));
        assert(graph.top + graph.height < geometry.height);
        assert(coffee_display_pressure_y(0, graph.top, graph.height) ==
               graph.top + graph.height);
        assert(coffee_display_pressure_y(120, graph.top, graph.height) ==
               graph.top);
        assert(coffee_display_pressure_y(160, graph.top, graph.height) ==
               graph.top);
        coffee_display_graph_layout_t pressure_graph = {};
        assert(coffee_display_graph_layout_for_canvas(
            geometry.width, geometry.height, true, &pressure_graph));
        assert(pressure_graph.left == graph.left);
        assert(pressure_graph.top == graph.top);
        assert(pressure_graph.width == graph.width);
        assert(pressure_graph.height == graph.height);
        assert(pressure_graph.pressure_axis);
        assert(pressure_graph.top + pressure_graph.height < geometry.height);
    }
    coffee_display_geometry_t invalid = {};
    assert(!coffee_display_geometry_for_rotation(4, &invalid));
    assert(!coffee_display_geometry_valid(nullptr));
    invalid.rotation = 1;
    invalid.width = 240;
    invalid.height = 320;
    assert(!coffee_display_geometry_valid(&invalid));
    coffee_display_graph_layout_t graph = {};
    assert(!coffee_display_graph_layout_for_canvas(320, 320, false, &graph));
    return 0;
}
