/* Included by the single native display owner, after its drawing helpers. */
#include "display_projection.h"

struct DisplayRenderState : coffee_display_projection_t {
    coffee_display_layout_t layout;
    DisplayCoefficient coefficient;
    double temperatures[COFFEE_GRAPH_POINTS], heaters[COFFEE_GRAPH_POINTS];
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

extern "C" void coffee_display_primitive(void *opaque, const coffee_display_ui_command_t *command) {
    display_ui_apply(*static_cast<M5Canvas *>(opaque), *command);
}

// Scratch is borrowed only for this pass. Keep the two 60-point series
// and decimal formatting workspace in the panel's existing PSRAM block.
struct DisplayJob {
    DisplayPass pass;
    coffee_display_cursor_t cursor;
    coffee_chart_readings_t chart;
    const coffee_machine_snapshot_t *machine;
    double *temperatures, *heaters;
    DisplayCoefficient *words;
    coffee_canvas_t *surface;
    bool stale;
#ifndef ESP_PLATFORM
    decltype(&coffee_display_primitive) primitive;
#endif
};
extern "C" uint64_t coffee_display_compose(DisplayJob *);

static __attribute__((noinline)) uint64_t display_render_pass(M5Canvas *canvas,
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph, DisplayRenderState &state, bool stale = false) {
    coffee_canvas_t surface = {};
    if (canvas) surface = display_surface(*canvas);
    DisplayJob job = {
        {state.machine.graph_head_us, &state.frame, &state.model, graph,
         nullptr, nullptr, nullptr, commands, count, canvas != nullptr, {}},
        {}, {}, &state.machine, state.temperatures, state.heaters,
        &state.coefficient, canvas ? &surface : nullptr, stale,
#ifndef ESP_PLATFORM
        coffee_display_primitive,
#endif
    };
    coffee_text_copy(job.pass.firmware, sizeof(job.pass.firmware), coffee_firmware_version);
    return coffee_display_compose(&job);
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
