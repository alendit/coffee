#ifndef COFFEE_DISPLAY_BINDINGS_HPP
#define COFFEE_DISPLAY_BINDINGS_HPP
#include "display_model.h"
#include "coffee_text.h"
extern "C" const char coffee_firmware_version[];

enum class DisplayAction : uint8_t {
    Done, Primitive, PanelText, Plan, Statistics, Summary, LiveGraph,
    Chart, ChartWithWindows,
};

struct DisplayPass {
    uint64_t head_us;
    const coffee_display_frame_t *frame;
    const coffee_display_model_t *model;
    const coffee_display_ui_graph_t *graph;
    const coffee_display_plan_t *plan;
    const coffee_display_statistics_t *statistics;
    const coffee_display_goal_t *goal;
    const coffee_display_ui_command_t *commands;
    size_t count;
    bool paint;
    char firmware[COFFEE_DISPLAY_UI_TEXT_BYTES];
};
typedef uint16_t DisplayCoefficient[192];
extern "C" DisplayAction coffee_display_next(const DisplayPass *, coffee_display_cursor_t *,
                                              DisplayCoefficient *);

#endif
