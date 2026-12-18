

struct TelemetryState {
    CoffeeMeter meter;
    CoffeeFrames frames;
    const coffee_capture_record_t *capture_record = nullptr;
    CoffeeShotRecorder shot_recorder{};
    coffee_brew_status_t thermal_brew_status = {};
    coffee_drive_inlet_t thermal_flow = {};
    uint64_t thermal_last_sample_us = 0;
    coffee_bookoo_timer_phase_observer_t bookoo_timer_phase = {};
    uint64_t last_frame_us = 0;
    uint64_t powered_at_us = 0;
    uint32_t lcc_bytes = 0;
    uint32_t gicar_bytes = 0;
    uint32_t sequence = 0;
    float temperature_c = NAN;
    float sensor_c = NAN;
    bool powered = false;
    bool stale_gap_active = false;
    uint32_t stop_input_lifecycle_epoch = 0;
    uint32_t stop_input_run_generation = 0;
    uint32_t stop_input_capture_sequence_cutoff = 0;
    uint64_t stop_input_admission_us = 0;
    bool stop_input_run_active = false;
    uint32_t telemetry_dropped_seen = 0;
    coffee_brew_input_t brew_input = {};
    CoffeeCycle cycle{};
    // Detached publications in task-owned PSRAM. Shared state receives
    // copies under the lock and never retains these addresses.
    coffee_shot_live_summary_t live = {};
    coffee_stop_input_snapshot_t stop = {};
    coffee_pressure_status_t flow_pressure_candidate = {};
};
