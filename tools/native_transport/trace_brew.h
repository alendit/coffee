// Record each completed turn of the existing lifecycle witness. Ignore
// padding and bytes beyond the NUL in fixed-capacity strings.
// Resolve the fixture in the tree being traced, including its private hooks.
#include <brew_runtime_host_test.h>
#include "brew_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void trace_turn(void) {
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t value;
    coffee_brew_runtime_status(&value);
    static FILE *stream;
    if (!stream) {
        const char *path = getenv("COFFEE_BREW_TRACE");
        if (path) stream = fopen(path, "w");
    }
    if (!stream) abort();

#define NUMBER(field) do { \
    const unsigned char *p = (const unsigned char *)&value.field; \
    for (size_t i = 0; i < sizeof(value.field); i++) fprintf(stream, "%02x", p[i]); \
    fputc(' ', stream); \
} while (0)
#define TEXT(field) do { \
    if (!memchr(value.field, 0, sizeof(value.field))) abort(); \
    fprintf(stream, "%s ", value.field); \
} while (0)
    NUMBER(sequence);
    NUMBER(steps);
    NUMBER(step_interval_count);
    NUMBER(step_overruns);
    NUMBER(telemetry_gap_generation);
    NUMBER(machine_event_sequence);
    NUMBER(machine_event_lost);
    NUMBER(command_id);
    NUMBER(command_result);
    NUMBER(last_step_us);
    NUMBER(max_step_us);
    NUMBER(last_cycle_us);
    NUMBER(max_cycle_us);
    NUMBER(last_bridge_us);
    NUMBER(max_bridge_us);
    NUMBER(average_interval_us);
    NUMBER(sensor_age_ms);
    NUMBER(configured);
    NUMBER(armed);
    NUMBER(engaged);
    NUMBER(phase);
    NUMBER(management_busy);
    NUMBER(brew_override_enabled);
    NUMBER(steam_override_enabled);
    NUMBER(preheat_override_enabled);
    NUMBER(control_mode);
    NUMBER(pid_demand);
    NUMBER(feedforward_demand);
    NUMBER(total_demand);
    NUMBER(estimated_flow_ml_s);
    NUMBER(sensor_temperature_c);
    NUMBER(steam_target_temperature_c);
    NUMBER(steam_pid_demand);
    NUMBER(preheat_target_temperature_c);
    NUMBER(preheat_pid_demand);
    NUMBER(temperature_learning.loaded);
    NUMBER(temperature_learning.pending);
    NUMBER(temperature_learning.reset_pending);
    NUMBER(temperature_learning.thermal_model_available);
    NUMBER(temperature_learning.thermal_fit_reason);
    NUMBER(temperature_learning.reserved);
    NUMBER(temperature_learning.thermal_fit_support_count);
    NUMBER(temperature_learning.revision);
    NUMBER(temperature_learning.reset_epoch);
    NUMBER(temperature_learning.heater_gain_micro_c_s);
    NUMBER(temperature_learning.heater_delay_ms);
    NUMBER(temperature_learning.thermal_fit_rmse_milli_c);
    NUMBER(temperature_learning.thermal_fit_sample_count);
    NUMBER(temperature_learning.thermal_fit_delay_grid_index);
    NUMBER(temperature_learning.thermal_fit_recipe_revision);
    TEXT(temperature_learning.thermal_fit_shot_id);
    TEXT(temperature_learning.thermal_fit_recipe_id);
    TEXT(temperature_learning.profile_key);
    TEXT(temperature_learning.error);
    NUMBER(active_heater_gain_micro_c_s);
    NUMBER(active_heater_delay_ms);
    TEXT(reason);
    NUMBER(active_model_source);
    NUMBER(loading_active);
    NUMBER(horizon_latched);
    NUMBER(reserved3);
    NUMBER(latched_horizon_us);
    NUMBER(loading.requested_us);
    NUMBER(loading.initial_c);
    NUMBER(loading.projected_c);
    NUMBER(loading.target_c);
    NUMBER(brew_path_owner_active);
    NUMBER(brew_path_pump_on);
    NUMBER(brew_path_valve_on);
    NUMBER(brew_path_flushing);
    TEXT(output_stop_shot_id);
    NUMBER(output_stop_decision_us);
    NUMBER(output_stop_predicted_mcg);
    NUMBER(output_stop_output_cg);
    NUMBER(output_stop_flow_cg_s);
    NUMBER(output_stop_scale_generation);
    NUMBER(output_stop_scale_sequence);
    NUMBER(output_stop_scale_received_us);
    NUMBER(output_stop_state);
    TEXT(last_stop.reason);
    NUMBER(last_stop.monotonic_us);
    NUMBER(last_stop.requested_monotonic_us);
    NUMBER(last_stop.first_pump_on_us);
    NUMBER(last_stop.recorder_started);
#undef NUMBER
#undef TEXT
    fputc('\n', stream);
    if (ferror(stream)) abort();
}
#define coffee_brew_runtime_host_test_task_once trace_turn
