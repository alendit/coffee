#include "display_geometry.h"
#include "display_graph_layout.h"

#include <assert.h>

int main(void) {
    assert(COFFEE_DISPLAY_DEFAULT_ROTATION == 1U);
    for (uint8_t rotation = 0; rotation < COFFEE_DISPLAY_ROTATION_COUNT;
         ++rotation) {
        coffee_display_geometry_t geometry = {0};
        coffee_display_graph_layout_t graph = {0};
        assert(coffee_display_geometry_for_rotation(rotation, &geometry));
        assert(coffee_display_geometry_valid(&geometry));
        assert(coffee_display_graph_layout_for_canvas(
            geometry.width, geometry.height, false, &graph));
        assert(graph.left == (rotation % 2 ? 48 : 40));
        assert(graph.top == (rotation % 2 ? 158 : 168));
        assert(graph.width == (rotation % 2 ? 224 : 148));
        assert(graph.height == (rotation % 2 ? 53 : 88));
        assert(graph.left_axis_x == (rotation % 2 ? 8 : 4));
        assert(graph.right_axis_x == (rotation % 2 ? 280 : 200));
        assert(graph.top + graph.height < geometry.height);
        coffee_display_graph_layout_t pressure_graph = {0};
        assert(coffee_display_graph_layout_for_canvas(
            geometry.width, geometry.height, true, &pressure_graph));
        assert(pressure_graph.left == graph.left);
        assert(pressure_graph.top == graph.top);
        assert(pressure_graph.width == graph.width);
        assert(pressure_graph.height == graph.height);
        assert(pressure_graph.pressure_axis);
        assert(pressure_graph.top + pressure_graph.height < geometry.height);
    }
    return 0;
}
