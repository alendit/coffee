/* Python composition witnesses drive the production brew owner through the
 * same platform fixture as the native runtime regression tests. */
#define main coffee_runtime_fixture_main
#include "test_brew_runtime_cycle.c"
#undef main

static uint64_t next_values[18];
static char next_shot_id[COFFEE_SHOT_ID_BYTES];
static float next_target;
static uint8_t next_address[6];
static coffee_ble_output_stop_snapshot_t next_scale;
static unsigned read_count;
static bool next_pending;

void coffee_test_stop_begin(void) { start_controlled_shot(); }

void coffee_test_stop_sample(const uint64_t *v, const char *shot_id,
        float target_g, const uint8_t *address,
        const coffee_ble_output_stop_snapshot_t *scale) {
    s_now_us = (int64_t)v[0];
    s_session_expiry_us = v[0] + SESSION_TTL_US;
    s_input.now_us = v[0];
    s_shot_live.start_monotonic_us = v[1];
    s_input.last_gicar_rx_us = v[2];
    s_input.last_lcc_rx_us = v[3];
    s_input.brew_button_rx_us = v[4];
    s_input.brew_rise_rx_us = v[5];
    s_stop_input.scale_received_us = v[6];
    s_stop_input.run_generation = (uint32_t)v[7];
    s_stop_input.lifecycle_epoch = (uint32_t)v[8];
    s_stop_input.telemetry_gap_generation = (uint32_t)v[9];
    s_input.telemetry_gap_generation = (uint32_t)v[9];
    s_stop_input.scale_generation = (uint32_t)v[10];
    s_stop_input.scale_sequence = (uint32_t)v[11];
    s_shot_live.scale_quality_flags = (uint32_t)v[12];
    s_shot_live.last_weight_delta_cg = (int32_t)v[13];
    s_stop_input.shot_reported_flow_cg_s = (int32_t)v[14];
    s_input.timer_state = (uint8_t)v[15];
    s_shot_live.phase = (uint8_t)v[16];
    const uint32_t flags = (uint32_t)v[17];
    s_stop_input.ready = !!(flags & 1);
    s_input.gicar_known = !!(flags & 2);
    s_input.lcc_known = !!(flags & 4);
    s_input.timer_known = !!(flags & 8);
    s_stop_input.target_valid = !!(flags & 16);
    s_shot_live.has_last_weight_delta = !!(flags & 32);
    s_shot_live.scale_eligible = !!(flags & 64);
    s_stop_input.scale_sample_valid = !!(flags & 128);
    s_input.brew_button = !!(flags & 256);
    s_stop_input.target_output_g = target_g;
    memcpy(s_stop_input.scale_address, address, 6);
    s_stop_input.scale_address_type = scale->address_type;
    s_stop_scale = *scale;
    snprintf(s_shot_live.shot_id, sizeof(s_shot_live.shot_id), "%s", shot_id);
    s_input.sensor_rx_us = s_input.pump_rx_us = s_input.valve_rx_us = v[0];
}

void coffee_test_stop_stage(const uint64_t *v, const char *shot_id,
        float target, const uint8_t *address,
        const coffee_ble_output_stop_snapshot_t *scale) {
    memcpy(next_values, v, sizeof(next_values));
    snprintf(next_shot_id, sizeof(next_shot_id), "%s", shot_id);
    next_target = target;
    memcpy(next_address, address, 6);
    next_scale = *scale;
    next_pending = true;
}

static void advance_at_second_read(void) {
    if (++read_count == 2 && next_pending) {
        coffee_test_stop_sample(next_values, next_shot_id, next_target,
            next_address, &next_scale);
        next_pending = false;
    }
}

int coffee_test_stop_admit(const char *id, uint32_t run, uint32_t epoch,
        int32_t runout, uint32_t delay, int32_t correction,
        uint32_t generation, uint32_t connection, int32_t target) {
    coffee_brew_command_t c = {0};
    c.kind = COFFEE_BREW_CMD_OUTPUT_STOP;
    c.stop_enabled = id[0] != '\0';
    snprintf(c.stop_shot_id, sizeof(c.stop_shot_id), "%s", id);
    c.stop_run_generation = run; c.stop_lifecycle_epoch = epoch;
    c.stop_runout_cg = runout; c.stop_delay_ms = delay;
    c.stop_learned_correction_cg = correction;
    c.stop_scale_generation = generation; c.stop_connection_generation = connection;
    c.stop_target_cg = target;
    coffee_brew_status_t status;
    (void)coffee_brew_runtime_command(&c, 100, &status);
    return status.command_result;
}

void coffee_test_stop_cycle(int64_t *v) {
    read_count = 0;
    s_stop_read_hook = advance_at_second_read;
    coffee_brew_runtime_host_test_task_once();
    s_stop_read_hook = NULL;
    next_pending = false;
    coffee_brew_status_t s;
    coffee_brew_runtime_status(&s);
    v[0] = s.output_stop_state;
    v[1] = (int64_t)s.output_stop_decision_us;
    v[2] = s.output_stop_output_cg; v[3] = s.output_stop_predicted_mcg;
    v[4] = s.output_stop_flow_cg_s;
    v[5] = s.output_stop_scale_generation; v[6] = s.output_stop_scale_sequence;
    v[7] = (int64_t)s.output_stop_scale_received_us;
    v[8] = s_lifecycle_stops;
}
