/* Included by the single native display owner, after its drawing helpers. */
#include "display_projection.h"

struct DisplayRenderState : coffee_display_projection_t {
    coffee_display_layout_t layout;
    DisplayCoefficient coefficient;
    double temperatures[COFFEE_GRAPH_POINTS], heaters[COFFEE_GRAPH_POINTS];
    uint64_t graph_sequence;
    wifi_ap_record_t network;
};

__attribute__((noinline))
void display_refresh_model(DisplayRenderState &state) {
    coffee_display_transition_t turn = {};
    coffee_data_plane_snapshot(&state.machine);
    coffee_data_plane_brew_runtime_snapshot(&state.input);
    coffee_brew_runtime_status(&state.brew);
    coffee_data_plane_pump_strength_status(&state.pump);
    coffee_data_plane_pressure_status(&state.pressure);
    coffee_ble_output_stop_snapshot(&state.scale);
    portENTER_CRITICAL(&s_lock);
    coffee_display_recipe_locked(&s_recipes, s_status.shot_live.start_monotonic_us, &state, &turn);
    portEXIT_CRITICAL(&s_lock);
    const uint64_t now = now_us();
    if (coffee_display_observe(&state, &turn, now))
        coffee_display_timing::coffee_display_utc(time(nullptr), state.model.frame.timestamp);
    const bool wake = coffee_display_project(&state, &turn, now, coffee_display_wifi(&state.network));
    portENTER_CRITICAL(&s_lock);
    coffee_display_publish_locked(&state.model);
    portEXIT_CRITICAL(&s_lock);
    if (wake) coffee_data_plane_control_owner_wake_ui();
}

#include "display_canvas.hpp"

static void display_chart(M5Canvas &canvas, DisplayRenderState &state, bool windows) {
    const auto &machine = state.machine;
    const auto &frame = state.frame;
    const bool temperature = frame.graph_mask & 1, heat = frame.graph_mask & 2;
    auto output = display_surface(canvas);
    const unsigned count = machine.graph_count < COFFEE_GRAPH_POINTS ?
        machine.graph_count : COFFEE_GRAPH_POINTS;
    for (unsigned j = 0; j < count; ++j) {
        state.temperatures[j] = temperature && machine.graph_tenths[j] != kNoGraphPoint ?
            machine.graph_tenths[j] / 10.0 : NAN;
        state.heaters[j] = heat && machine.heater_graph_percent[j] != kNoGraphPoint ?
            machine.heater_graph_percent[j] : NAN;
    }
    const coffee_chart_readings_t data = {
        temperature ? frame.value[COFFEE_DISPLAY_FIELD_display_target] : NAN,
        machine.graph_head_us, state.temperatures, state.heaters, machine.graph_timestamps_us,
        windows ? &state.model : nullptr, static_cast<uint16_t>(count),
        static_cast<uint16_t>(count), temperature, heat};
    coffee_display_paint(&output, nullptr, nullptr, &data);
}

static __attribute__((noinline)) uint64_t display_render_pass(M5Canvas *canvas,
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph, DisplayRenderState &state) {
    const auto &frame = state.frame;
    DisplayPass pass = {
        state.machine.graph_head_us, &frame, &state.model, graph,
        frame.view == COFFEE_DISPLAY_PLAN ? &frame.plan : nullptr,
        frame.view == COFFEE_DISPLAY_STATISTICS ||
            (frame.view == COFFEE_DISPLAY_STANDBY && frame.statistics.loaded) ?
                &frame.statistics : nullptr,
        frame.view == COFFEE_DISPLAY_BREW ? &frame.goal : nullptr,
        commands, count, canvas != nullptr, {},
    };
    coffee_text_copy(pass.firmware, sizeof(pass.firmware), coffee_firmware_version);
    coffee_display_cursor_t cursor = {};
    for (;;) {
        const auto action = coffee_display_next(&pass, &cursor, &state.coefficient);
        if (action == DisplayAction::Done) return cursor.signature;
        if (!canvas) return 0;
        switch (action) {
            case DisplayAction::Paint: {
                auto output = display_surface(*canvas);
                coffee_display_paint(&output, &pass, &cursor, nullptr);
                break;
            }
            case DisplayAction::Chart:
            case DisplayAction::ChartWithWindows:
                display_chart(*canvas, state, action == DisplayAction::ChartWithWindows);
                break;
            case DisplayAction::Primitive:
                display_ui_apply(*canvas, cursor.command);
                break;
            default: return 0;
        }
    }
}

#ifndef ESP_PLATFORM
uint64_t display_frame_signature(const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph, DisplayRenderState &state) {
    return display_render_pass(nullptr, commands, count, graph, state);
}
void display_retained_apply(M5Canvas &canvas, const coffee_display_ui_command_t *commands,
    size_t count, const coffee_display_ui_graph_t *graph, DisplayRenderState &state) {
    display_render_pass(&canvas, commands, count, graph, state);
}
#endif
