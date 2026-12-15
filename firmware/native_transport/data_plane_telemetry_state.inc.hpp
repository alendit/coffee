

struct TelemetryState {
    const coffee_capture_record_t *capture_record = nullptr;
#ifdef ESP_PLATFORM
    static constexpr auto machine_event_callback = machine_event_push_frame;
#else
    void (*machine_event_callback)(const uint8_t *, uint8_t, uint64_t,
                                   const coffee_capture_record_t *) = nullptr;
#endif
    CoffeeShotRecorder shot_recorder{};
    coffee_brew_status_t thermal_brew_status = {};
    coffee_pump_flow_controller_t thermal_flow = {};
    uint64_t thermal_last_sample_us = 0;
    coffee_bookoo_timer_phase_observer_t bookoo_timer_phase = {};
    uint8_t gicar_buffer[2U * COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH] = {};
    uint64_t gicar_times[2U * COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH] = {};
    size_t gicar_length = 0;
    GicarEgressParser gicar_egress;
    uint8_t lcc_buffer[2U * COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH] = {};
    uint64_t lcc_times[2U * COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH] = {};
    size_t lcc_length = 0;
    uint64_t last_frame_us = 0;
    uint64_t powered_at_us = 0;
    uint64_t shot_started_us = 0;
    uint64_t stock_idle_since_us = 0;
    uint32_t last_shot_ms = 0;
    uint64_t native_shot_start_us = 0;
    char native_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    uint64_t native_shot_stop_us = 0;
    int brew_active = -1;
    int brew_input_active = -1;
    uint64_t shot_recorder_last_us = 0;
    float shot_display_temperature_c = NAN;
    float shot_display_offset_c = NAN;
    bool gicar_egress_gap_active = false;
    uint64_t heater_times[1024] = {};
    bool heater_values[1024] = {};
    size_t heater_head = 0;
    size_t heater_count = 0;
    uint32_t heater_on = 0;
    uint32_t lcc_bytes = 0;
    uint32_t gicar_bytes = 0;
    uint32_t sequence = 0;
    float temperature_c = NAN;
    float sensor_c = NAN;
    int16_t graph[COFFEE_GRAPH_POINTS] = {};
    int16_t heater_graph[COFFEE_GRAPH_POINTS] = {};
    uint8_t graph_count = 0;
    uint64_t graph_at_us = 0;
    uint32_t graph_epoch = 1;
    uint64_t graph_sequence = 0;
    uint64_t graph_timestamps_us[COFFEE_GRAPH_POINTS] = {};
    bool powered = false;
    bool steam_mode = false;
    bool steam_mode_known = true;  // Assumed brew baseline at controller start.
    uint64_t steam_mode_on_us = 0;
    bool steam_button_armed = false;
    bool native_shot_timer_owned = false;
    bool suppress_egress_brew_edges = false;
    bool lcc_pump_edge_armed = false;
    bool steam_pump_pending = false;
    uint64_t steam_pump_since_us = 0;
    uint64_t steam_rearm_after_us = 0;
    uint8_t steam_mode_source = COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW;
    bool stale_gap_active = false;
    uint32_t stop_input_lifecycle_epoch = 0;
    uint32_t stop_input_run_generation = 0;
    uint32_t stop_input_capture_sequence_cutoff = 0;
    uint64_t stop_input_admission_us = 0;
    bool stop_input_run_active = false;
    uint32_t telemetry_dropped_seen = 0;
    coffee_brew_input_t brew_input = {};
    coffee_cleaning_state_t cleaning = {};
    /* Read-only filtered-pressure input prepared for the brew owner. */
    coffee_pressure_status_t flow_pressure_candidate = {};
};
uint32_t s_brew_pump_command_generation = 1U;
