#include "brew_runtime_host_test.h"
#include "brew_runtime_host_port.h"

#include "brew_runtime.h"
#include "data_plane.h"
#include "control_core.h"
#include "builtin_protocol.h"
#include "coffee_ble.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_SESSION "native-test-session"
#define SESSION_TTL_US 60000000ULL
#define TEST_CLEANING_QUALIFICATION_US 1000000ULL

static int64_t s_now_us = 1000000;
static uint32_t s_task_period_calls;
static TickType_t s_last_task_period_ticks;
static uint32_t s_management_mutex_takes;
static uint32_t s_heap_allocations;
static uint64_t s_session_expiry_us;
static bool s_force_expired;
static bool s_input_available;
static bool s_revoke_on_step;
static coffee_brew_input_t s_input;
static coffee_shot_live_summary_t s_shot_live;
static coffee_stop_input_snapshot_t s_stop_input;
static coffee_ble_output_stop_snapshot_t s_stop_scale;
static uint32_t s_auto_stop_admissions;
static bool s_refuse_next_auto_stop;
static bool s_refuse_next_path_off;
static uint32_t s_staged_decisions;
static bool s_staged_finish;
static bool s_staged_selected;
static bool s_staged_pump_off;
static uint32_t s_pump_on_programs;
static bool s_refuse_heater_renew;
static void (*s_stop_read_hook)(void);
static coffee_brew_request_snapshot_t s_native_request_snapshot;
static uint8_t s_selected_recipe_valid;
static float s_selected_recipe_target_temperature_c;
static uint8_t s_preinfusion_enabled;
static coffee_temperature_learning_control_state_t s_temperature_learning_snapshot;
static uint64_t s_machine_powered_at_us = 1U;
static coffee_machine_event_ring_t s_machine_event_ring;
static uint32_t s_session_renew_calls;
static uint32_t s_button_renew_calls;
static uint32_t s_claim_calls;
static uint32_t s_program_calls;
static uint32_t s_owner_renew_calls;
static uint32_t s_release_calls;
static uint32_t s_path_program_calls;
static uint32_t s_cleaning_handoff_calls;
static uint32_t s_lifecycle_requests;
static uint32_t s_lifecycle_admissions;
static uint32_t s_lifecycle_starts;
static uint32_t s_lifecycle_stops;
static uint32_t s_control_owner_wake_calls;
static uint32_t s_lifecycle_cancels;
static uint8_t s_lifecycle_terminal_status;
static char s_lifecycle_reason[COFFEE_SHOT_STOP_REASON_BYTES];
static uint8_t s_lifecycle_thermal_close_reason;
static uint32_t s_flush_target_calls;
static bool s_physical_brew_held;
static coffee_brew_input_t s_gesture_input;
static bool s_flush_target_active;
static bool s_flush_target_accept;
static uint32_t s_plugin_step_calls;
static uint32_t s_plugin_reset_calls;
static char s_module_path[96];
static uint8_t s_last_plugin_extraction_active;
static float s_last_plugin_sensor_temperature;
static bool s_model_feedback_mode;
static bool s_use_real_pid;
static bool s_fail_next_pid_step;
static bool s_delay_admission_snapshot;
static uint32_t s_bridge_delay_us;
static bool s_override_plugin_demand;
static float s_plugin_demand;
static uint64_t s_last_program_origin_us;
static uint32_t s_last_program_period_us;
static uint32_t s_last_program_on_us;
static coffee_control_core_t s_control_core;
static bool s_control_core_enabled;
static bool s_native_output_owner_claimed;
static uint8_t s_preinfusion_failure_reason;
static uint32_t s_preinfusion_generation;
static char s_preinfusion_shot_id[COFFEE_SHOT_ID_BYTES];
static uint32_t s_fail_terminal_calls;
static void start_controlled_shot(void);

static void add_bridge_delay(void) {
    s_now_us += (int64_t)s_bridge_delay_us;
}

typedef struct {
    uint32_t configured;
} plugin_state_t;

uint32_t coffee_brew_algorithm_state_size(void);
int coffee_brew_algorithm_configure(
    void *state, const coffee_brew_algorithm_config_t *config);
void coffee_brew_algorithm_reset(void *state);
int coffee_brew_algorithm_step(
    void *state, const coffee_brew_algorithm_config_t *config,
    const coffee_brew_algorithm_input_t *input,
    coffee_brew_algorithm_output_t *output);

int64_t esp_timer_get_time(void) {
    return s_now_us;
}

void *heap_caps_malloc(size_t bytes, int capabilities) {
    (void)capabilities;
    ++s_heap_allocations;
    return malloc(bytes);
}

void *heap_caps_calloc(size_t count, size_t bytes, int capabilities) {
    (void)capabilities;
    ++s_heap_allocations;
    return calloc(count, bytes);
}

void heap_caps_free(void *memory) {
    free(memory);
}

BaseType_t xTaskCreatePinnedToCore(void (*entry)(void *), const char *name,
    uint32_t stack_bytes, void *argument, uint32_t priority,
    TaskHandle_t *task, int core_id) {
    (void)entry;
    (void)name;
    (void)stack_bytes;
    (void)argument;
    (void)priority;
    (void)core_id;
    *task = (TaskHandle_t)(uintptr_t)1U;
    return pdPASS;
}

TickType_t xTaskGetTickCount(void) { return 0; }

void vTaskDelayUntil(TickType_t *wake, TickType_t ticks) {
    if (wake != NULL) *wake += ticks;
    s_last_task_period_ticks = ticks;
    ++s_task_period_calls;
}

void vTaskDelay(TickType_t ticks) {
    (void)ticks;
    coffee_brew_runtime_host_test_task_once();
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) {
    return (SemaphoreHandle_t)(uintptr_t)1U;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks) {
    (void)mutex;
    (void)ticks;
    ++s_management_mutex_takes;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex) {
    (void)mutex;
    return pdTRUE;
}

int mbedtls_sha256(const unsigned char *input, size_t length,
                   unsigned char output[32], int is224) {
    (void)input;
    (void)length;
    (void)is224;
    memset(output, 0, 32);
    return 0;
}

void coffee_data_plane_control_owner_wake(void) {
    ++s_control_owner_wake_calls;
}

bool coffee_data_plane_brew_input(coffee_brew_input_t *input) {
    if (!s_input_available || input == NULL) return false;
    *input = s_input; /* Deliberately retains the last published now_us. */
    input->machine_event_sequence = s_machine_event_ring.sequence;
    input->machine_event_lost = s_machine_event_ring.lost;
    return true;
}

void coffee_data_plane_brew_request_snapshot(coffee_brew_request_snapshot_t *request) {
    *request = s_native_request_snapshot;
}

bool coffee_data_plane_brew_runtime_snapshot(
    coffee_brew_runtime_snapshot_t *snapshot) {
    if (!s_input_available || snapshot == NULL) return false;
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->input = s_input;
    snapshot->machine_powered_at_us = s_machine_powered_at_us;
    snapshot->input.machine_event_sequence = s_machine_event_ring.sequence;
    snapshot->input.machine_event_lost = s_machine_event_ring.lost;
    snapshot->shot_live = s_shot_live;
    snapshot->native_request = s_native_request_snapshot;
    snapshot->pump_recipe.profile_kind = s_staged_finish ? COFFEE_RECIPE_STAGES :
        s_native_request_snapshot.profile_kind;
    snapshot->selected_recipe_valid = s_selected_recipe_valid;
    snapshot->selected_recipe_target_temperature_c =
        s_selected_recipe_target_temperature_c;
    snapshot->preinfusion_enabled = s_preinfusion_enabled;
    snapshot->preinfusion_failure_reason = s_preinfusion_failure_reason;
    snapshot->preinfusion_generation = s_preinfusion_generation;
    memcpy(snapshot->preinfusion_shot_id, s_preinfusion_shot_id,
           sizeof(snapshot->preinfusion_shot_id));
    snapshot->temperature_learning = s_temperature_learning_snapshot;
    snprintf(snapshot->runtime_id, sizeof(snapshot->runtime_id), "runtime-test");
    snapshot->stop_input_run_generation = s_stop_input.run_generation ?
        s_stop_input.run_generation : 1;
    snapshot->stop_input_lifecycle_epoch = s_stop_input.lifecycle_epoch ?
        s_stop_input.lifecycle_epoch : 1;
    snapshot->temperature_learning_reset_epoch =
        s_temperature_learning_snapshot.reset_epoch != 0 ?
            s_temperature_learning_snapshot.reset_epoch : 1U;
    return true;
}

bool coffee_data_plane_stop_input_snapshot(uint32_t run,
        coffee_stop_input_snapshot_t *snapshot) {
    if (s_stop_read_hook) s_stop_read_hook();
    if (!s_input_available || run != s_stop_input.run_generation) return false;
    *snapshot = s_stop_input;
    snapshot->brew_input = s_input;
    snapshot->shot_live = s_shot_live;
    snapshot->read_us = (uint64_t)s_now_us;
    return true;
}

bool coffee_ble_output_stop_snapshot(coffee_ble_output_stop_snapshot_t *snapshot) {
    *snapshot = s_stop_scale;
    return true;
}

bool coffee_data_plane_brew_pump_decision_step(
    const coffee_brew_runtime_snapshot_t *snapshot,
    coffee_brew_pump_decision_status_t *status) {
    if (snapshot->pump_recipe.profile_kind != COFFEE_RECIPE_STAGES ||
        (snapshot->shot_live.phase != COFFEE_SHOT_LIVE_MACHINE &&
         snapshot->native_request.execution_start_us == 0)) return false;
    s_staged_decisions++;
    status->profile_active = 1;
    status->profile_pump = s_staged_pump_off ? COFFEE_PROFILE_PUMP_OFF : COFFEE_PROFILE_PUMP_WATER_FLOW;
    status->profile_pump_on = !s_staged_pump_off;
    status->profile_exit = s_staged_finish ? COFFEE_PROFILE_FINISH : 0;
    return true;
}


bool coffee_data_plane_temperature_learning_status(
    coffee_temperature_learning_runtime_status_t *status) {
    if (status == NULL) return false;
    *status = s_temperature_learning_snapshot;
    return true;
}

bool coffee_data_plane_machine_events(uint32_t after_sequence, uint8_t limit,
    coffee_machine_event_batch_t *batch) {
    return coffee_machine_event_ring_read(&s_machine_event_ring,
                                          after_sequence, limit, batch);
}

int coffee_data_plane_brew_asset_writer_state(uint32_t token) {
    (void)token;
    return 0;
}

bool coffee_uart_brew_session_valid(const char *session_id) {
    return session_id != NULL && strcmp(session_id, TEST_SESSION) == 0 &&
        !s_force_expired && (uint64_t)s_now_us < s_session_expiry_us;
}

bool coffee_uart_brew_session_renew(const char *session_id, uint32_t epoch) {
    (void)epoch;
    s_session_renew_calls++;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    s_session_expiry_us = (uint64_t)s_now_us + SESSION_TTL_US;
    add_bridge_delay();
    return true;
}

bool coffee_uart_brew_claim(const char *session_id, uint32_t owner_id,
                            uint32_t epoch) {
    (void)epoch;
    s_claim_calls++;
    bool claimed = owner_id == COFFEE_BREW_OWNER_ID &&
        coffee_uart_brew_session_valid(session_id);
    if (claimed) add_bridge_delay();
    return claimed;
}

bool coffee_uart_brew_program(const char *session_id, uint32_t owner_id,
                              uint32_t epoch, uint64_t origin_us,
                              uint32_t period_us, uint32_t on_us) {
    (void)epoch;
    if (owner_id != COFFEE_BREW_OWNER_ID ||
        !coffee_uart_brew_session_valid(session_id)) return false;
    s_program_calls++;
    s_last_program_origin_us = origin_us;
    s_last_program_period_us = period_us;
    s_last_program_on_us = on_us;
    add_bridge_delay();
    return true;
}

bool coffee_uart_brew_renew(const char *session_id, uint32_t owner_id,
                            uint32_t epoch) {
    (void)epoch;
    if (s_refuse_heater_renew || owner_id != COFFEE_BREW_OWNER_ID ||
        !coffee_uart_brew_session_valid(session_id)) return false;
    s_owner_renew_calls++;
    add_bridge_delay();
    return true;
}

void coffee_uart_brew_release(const char *session_id, uint32_t owner_id) {
    if (session_id != NULL && owner_id == COFFEE_BREW_OWNER_ID) {
        s_release_calls++;
        add_bridge_delay();
    }
}

bool coffee_uart_brew_button_claim(const char *session_id, uint32_t epoch) {
    (void)epoch;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    if (!s_control_core_enabled) return true;
    bool enabled[COFFEE_TRANSPORT_PORTS] = {false, true};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {{0}};
    const coffee_builtin_frame_descriptor_t *gicar =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    if (gicar == NULL) return false;
    descriptors[COFFEE_DIR_GICAR_TO_LCC].length = gicar->length;
    descriptors[COFFEE_DIR_GICAR_TO_LCC].header = gicar->header;
    descriptors[COFFEE_DIR_GICAR_TO_LCC].checksum_start = gicar->checksum_start;
    descriptors[COFFEE_DIR_GICAR_TO_LCC].checksum_end = gicar->checksum_end;
    descriptors[COFFEE_DIR_GICAR_TO_LCC].checksum_offset = gicar->checksum_offset;
    descriptors[COFFEE_DIR_GICAR_TO_LCC].checksum_mask = gicar->checksum_mask;
    descriptors[COFFEE_DIR_GICAR_TO_LCC].hold_us = gicar->hold_us;
    memcpy(descriptors[COFFEE_DIR_GICAR_TO_LCC].editable_mask,
           gicar->editable_mask, gicar->length);
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    masks[COFFEE_DIR_GICAR_TO_LCC][1] = 0x08U;
    const bool claimed = coffee_control_service_claim(&s_control_core, session_id,
            COFFEE_BREW_BUTTON_OWNER_ID, enabled, descriptors, masks,
            (uint64_t)s_now_us, 500U) == COFFEE_CONTROL_OK;
    if (!claimed) return false;
    return coffee_uart_brew_button_suppress(session_id, epoch);
}

bool coffee_uart_brew_button_suppress(const char *session_id, uint32_t epoch) {
    (void)epoch;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    if (!s_control_core_enabled) return true;
    coffee_control_program_step_t step = {0};
    step.duration_frames = 1U;
    return coffee_control_service_program(&s_control_core, session_id,
        COFFEE_BREW_BUTTON_OWNER_ID, COFFEE_DIR_GICAR_TO_LCC,
        0U, false, true, 1U, &step, (uint64_t)s_now_us) ==
        COFFEE_CONTROL_OK;
}

bool coffee_uart_brew_button_renew(const char *session_id, uint32_t epoch) {
    (void)epoch;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    s_button_renew_calls++;
    if (s_control_core_enabled) {
        uint64_t expires_us = 0;
        if (coffee_control_service_renew(&s_control_core, session_id,
                COFFEE_BREW_BUTTON_OWNER_ID, (uint64_t)s_now_us, 500U,
                &expires_us) != COFFEE_CONTROL_OK) return false;
    }
    return true;
}

void coffee_uart_brew_button_release(const char *session_id) {
    if (!coffee_uart_brew_session_valid(session_id)) return;
    if (s_control_core_enabled)
        (void)coffee_control_service_release(&s_control_core, session_id,
            COFFEE_BREW_BUTTON_OWNER_ID, (uint64_t)s_now_us);
}

bool coffee_uart_brew_output_claim(const char *session_id, uint32_t epoch) {
    (void)epoch;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    if (!s_control_core_enabled) {
        s_native_output_owner_claimed = true;
        return true;
    }
    bool enabled[COFFEE_TRANSPORT_PORTS] = {true, false};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {{0}};
    const coffee_builtin_frame_descriptor_t *lcc =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    if (lcc == NULL) return false;
    descriptors[COFFEE_DIR_LCC_TO_GICAR].length = lcc->length;
    descriptors[COFFEE_DIR_LCC_TO_GICAR].header = lcc->header;
    descriptors[COFFEE_DIR_LCC_TO_GICAR].checksum_start = lcc->checksum_start;
    descriptors[COFFEE_DIR_LCC_TO_GICAR].checksum_end = lcc->checksum_end;
    descriptors[COFFEE_DIR_LCC_TO_GICAR].checksum_offset = lcc->checksum_offset;
    descriptors[COFFEE_DIR_LCC_TO_GICAR].checksum_mask = lcc->checksum_mask;
    descriptors[COFFEE_DIR_LCC_TO_GICAR].hold_us = lcc->hold_us;
    memcpy(descriptors[COFFEE_DIR_LCC_TO_GICAR].editable_mask,
           lcc->editable_mask, lcc->length);
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    masks[COFFEE_DIR_LCC_TO_GICAR][2] = 0x30U;
    s_native_output_owner_claimed = coffee_control_service_claim(&s_control_core, session_id,
        COFFEE_BREW_OUTPUT_OWNER_ID, enabled, descriptors, masks,
        (uint64_t)s_now_us, 500U) == COFFEE_CONTROL_OK;
    return s_native_output_owner_claimed;
}

bool coffee_uart_brew_output_program(const char *session_id, uint32_t epoch,
                                     bool pump_on, bool valve_on) {
    (void)epoch;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    s_path_program_calls++;
    if (!pump_on && !valve_on && s_refuse_next_path_off) {
        s_refuse_next_path_off = false;
        return false;
    }
    if (pump_on) ++s_pump_on_programs;
    if (s_control_core_enabled) {
        coffee_control_program_step_t step = {0};
        step.duration_frames = 1U;
        step.values[2] = (pump_on ? 0x10U : 0U) | (valve_on ? 0x20U : 0U);
        if (coffee_control_service_program(&s_control_core, session_id,
                COFFEE_BREW_OUTPUT_OWNER_ID, COFFEE_DIR_LCC_TO_GICAR,
                0U, false, true, 1U, &step, (uint64_t)s_now_us) !=
                COFFEE_CONTROL_OK) return false;
    }
    s_input.pump = pump_on;
    s_input.valve = valve_on;
    s_input.pump_rx_us = (uint64_t)s_now_us;
    s_input.valve_rx_us = (uint64_t)s_now_us;
    return true;
}

bool coffee_uart_brew_output_renew(const char *session_id, uint32_t epoch) {
    (void)epoch;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    if (s_control_core_enabled) {
        uint64_t expires_us = 0;
        if (coffee_control_service_renew(&s_control_core, session_id,
                COFFEE_BREW_OUTPUT_OWNER_ID, (uint64_t)s_now_us, 500U,
                &expires_us) != COFFEE_CONTROL_OK) return false;
    }
    return true;
}

void coffee_uart_brew_output_release(const char *session_id) {
    if (coffee_uart_brew_session_valid(session_id)) {
        if (s_control_core_enabled)
            (void)coffee_control_service_release(&s_control_core, session_id,
                COFFEE_BREW_OUTPUT_OWNER_ID, (uint64_t)s_now_us);
        s_native_output_owner_claimed = false;
    }
}

bool coffee_uart_preinfusion_update(const char *shot_id, uint32_t generation,
    bool active, bool pump_enabled) {
    if (!s_control_core_enabled) return true;
    if (!s_native_output_owner_claimed) return false;
    return coffee_control_preinfusion_update(&s_control_core, shot_id,
        generation, COFFEE_BREW_OUTPUT_OWNER_ID, active, pump_enabled,
        (uint64_t)s_now_us) ==
        COFFEE_CONTROL_OK;
}

bool coffee_uart_brew_cleaning_handoff(const char *session_id,
                                       uint32_t epoch) {
    (void)epoch;
    if (!coffee_uart_brew_session_valid(session_id)) return false;
    s_cleaning_handoff_calls++;
    return true;
}

bool coffee_data_plane_brew_lifecycle(uint8_t kind, uint64_t at_us,
                                      uint8_t terminal_status,
                                      uint8_t thermal_close_reason,
                                      const char *stop_reason) {
    if (at_us == 0) return false;
    if ((kind == COFFEE_BREW_LIFECYCLE_STOP ||
         kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP) &&
        s_fail_terminal_calls != 0) {
        --s_fail_terminal_calls;
        return false;
    }
    if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) ++s_lifecycle_requests;
    else if (kind == COFFEE_BREW_LIFECYCLE_ADMISSION)
        ++s_lifecycle_admissions;
    else if (kind == COFFEE_BREW_LIFECYCLE_START) ++s_lifecycle_starts;
    else if (kind == COFFEE_BREW_LIFECYCLE_STOP ||
             kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP) {
        ++s_lifecycle_stops;
        s_lifecycle_terminal_status = terminal_status;
        assert(stop_reason && *stop_reason);
        snprintf(s_lifecycle_reason, sizeof(s_lifecycle_reason), "%s", stop_reason);
        s_lifecycle_thermal_close_reason = thermal_close_reason;
    }
    else if (kind == COFFEE_BREW_LIFECYCLE_CANCEL) ++s_lifecycle_cancels;
    if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
        memset(&s_native_request_snapshot, 0,
               sizeof(s_native_request_snapshot));
        s_native_request_snapshot.valid = 1U;
        s_native_request_snapshot.profile_kind = s_staged_selected ?
            COFFEE_RECIPE_STAGES : COFFEE_RECIPE_VICTORIA;
        s_native_request_snapshot.preinfusion_enabled = s_preinfusion_enabled;
        s_native_request_snapshot.recipe_revision = 2U;
        s_native_request_snapshot.requested_us = at_us;
        s_native_request_snapshot.target_temperature_c = 94.0f;
        s_native_request_snapshot.target_time_s = 30.0f;
        s_native_request_snapshot.target_output_g = 36.0f;
        s_native_request_snapshot.target_flow_g_s = 1.2f;
        s_native_request_snapshot.bloom_duration_s = 0.1f;
        snprintf(s_native_request_snapshot.shot_id,
                 sizeof(s_native_request_snapshot.shot_id), "schedule-shot");
        snprintf(s_native_request_snapshot.recipe_id,
                 sizeof(s_native_request_snapshot.recipe_id), "recipe-test");
    } else if (kind == COFFEE_BREW_LIFECYCLE_ADMISSION) {
        if (!s_delay_admission_snapshot)
            s_native_request_snapshot.admission_us = at_us;
    } else if (kind == COFFEE_BREW_LIFECYCLE_START) {
        s_native_request_snapshot.execution_start_us = at_us;
    } else if (kind == COFFEE_BREW_LIFECYCLE_CANCEL ||
               kind == COFFEE_BREW_LIFECYCLE_STOP ||
               kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP) {
        memset(&s_native_request_snapshot, 0,
               sizeof(s_native_request_snapshot));
    }
    return true;
}

bool coffee_data_plane_brew_flush_override(bool active) {
    ++s_flush_target_calls;
    if (active && !s_flush_target_accept) return false;
    s_flush_target_active = active;
    return true;
}

bool coffee_data_plane_pump_strength_auto_stop_admit(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admitted_us) {
    if (s_refuse_next_auto_stop) {
        s_refuse_next_auto_stop = false;
        return false;
    }
    bool admitted = shot_id != NULL && owner_id == COFFEE_BREW_OWNER_ID &&
        run_generation == (s_stop_input.run_generation ? s_stop_input.run_generation : 1U) &&
        lifecycle_epoch == (s_stop_input.lifecycle_epoch ? s_stop_input.lifecycle_epoch : 1U) &&
        admitted_us != 0;
    if (admitted) s_auto_stop_admissions++;
    return admitted;
}

bool coffee_data_plane_pump_strength_auto_stop_cancel(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch) {
    (void)shot_id;
    (void)owner_id;
    (void)run_generation;
    (void)lifecycle_epoch;
    return true;
}

static uint32_t plugin_abi(void) {
    return COFFEE_BREW_ALGORITHM_ABI_VERSION;
}

static uint32_t plugin_state_size(void) {
    return s_use_real_pid ? coffee_brew_algorithm_state_size() :
        sizeof(plugin_state_t);
}

static int plugin_configure(void *state,
    const coffee_brew_algorithm_config_t *config) {
    if (state == NULL || config == NULL ||
        config->abi_version != COFFEE_BREW_ALGORITHM_ABI_VERSION) return -1;
    if (s_use_real_pid)
        return coffee_brew_algorithm_configure(state, config);
    ((plugin_state_t *)state)->configured = 1;
    return 0;
}

static void plugin_reset(void *state) {
    if (state != NULL) {
        s_plugin_reset_calls++;
        if (s_use_real_pid) coffee_brew_algorithm_reset(state);
    }
}

static int plugin_step(void *state,
    const coffee_brew_algorithm_config_t *config,
    const coffee_brew_algorithm_input_t *input,
    coffee_brew_algorithm_output_t *output) {
    if (state == NULL || config == NULL || input == NULL || output == NULL ||
        (!s_use_real_pid && ((plugin_state_t *)state)->configured == 0)) return -1;
    s_plugin_step_calls++;
    s_last_plugin_extraction_active = input->extraction_active;
    s_last_plugin_sensor_temperature = input->sensor_temperature_c;
    if (s_fail_next_pid_step) {
        s_fail_next_pid_step = false;
        return -1;
    }
    if (s_use_real_pid) {
        const int result = coffee_brew_algorithm_step(state, config, input,
                                                      output);
        if (s_revoke_on_step) {
            s_revoke_on_step = false;
            coffee_brew_runtime_revoke(TEST_SESSION, "test_policy_cancel",
                                      "test_brew_runtime_cycle.plugin_step");
        }
        return result;
    }
    output->pid_demand = 0.5f;
    output->feedforward_demand = input->external_feedforward_demand;
    output->total_demand = fminf(1.0f, fmaxf(0.0f, input->idle_duty +
        output->pid_demand + output->feedforward_demand));
    output->estimated_flow_ml_s = input->extraction_active ? 1.0f : 0.0f;
    if (s_model_feedback_mode) {
        const float target = config->target_temperature_c + config->e_c;
        output->pid_demand = config->kp *
            (target - input->sensor_temperature_c);
        output->feedforward_demand = input->external_feedforward_demand;
        output->total_demand = fminf(1.0f, fmaxf(0.0f,
            input->idle_duty + output->pid_demand +
                output->feedforward_demand));
    }
    if (s_override_plugin_demand) {
        output->pid_demand = s_plugin_demand;
        output->feedforward_demand = 0.0f;
        output->total_demand = fminf(1.0f, fmaxf(0.0f,
            input->idle_duty + s_plugin_demand));
    }
    if (s_revoke_on_step) {
        s_revoke_on_step = false;
        coffee_brew_runtime_revoke(TEST_SESSION, "test_policy_cancel",
                                  "test_brew_runtime_cycle.plugin_step");
    }
    return 0;
}

static void *function_symbol(const void *function, size_t size) {
    void *symbol = NULL;
    assert(size == sizeof(symbol));
    memcpy(&symbol, function, size);
    return symbol;
}

static void *loader_open(void *context, const char *path) {
    snprintf(s_module_path, sizeof(s_module_path), "%s", path);
    return context;
}

static void *loader_symbol(void *context, void *handle, const char *name) {
    (void)context;
    (void)handle;
#define SYMBOL(symbol_name, function_name) \
    if (strcmp(name, symbol_name) == 0) { \
        __typeof__(&function_name) function = &function_name; \
        return function_symbol(&function, sizeof(function)); \
    }
    SYMBOL(COFFEE_BREW_EXPORT_ABI, plugin_abi)
    SYMBOL(COFFEE_BREW_EXPORT_STATE_SIZE, plugin_state_size)
    SYMBOL(COFFEE_BREW_EXPORT_CONFIGURE, plugin_configure)
    SYMBOL(COFFEE_BREW_EXPORT_RESET, plugin_reset)
    SYMBOL(COFFEE_BREW_EXPORT_STEP, plugin_step)
#undef SYMBOL
    return NULL;
}

static int loader_close(void *context, void *handle) {
    (void)context;
    (void)handle;
    return 0;
}

static bool loader_preflight(void *context, const char *path,
    char *reason, size_t reason_capacity) {
    (void)context;
    (void)path;
    if (reason_capacity != 0) reason[0] = '\0';
    return true;
}

static void *loader_allocate(void *context, size_t bytes) {
    (void)context;
    return calloc(1, bytes);
}

static void loader_deallocate(void *context, void *memory) {
    (void)context;
    free(memory);
}

static void setup_runtime(bool input_available) {
    s_session_expiry_us = (uint64_t)s_now_us + SESSION_TTL_US;
    s_force_expired = false;
    s_input_available = input_available;
    s_machine_powered_at_us = 1U;
    s_revoke_on_step = false;
    memset(&s_input, 0, sizeof(s_input));
    memset(&s_shot_live, 0, sizeof(s_shot_live));
    memset(&s_stop_input, 0, sizeof(s_stop_input));
    memset(&s_stop_scale, 0, sizeof(s_stop_scale));
    s_auto_stop_admissions = 0;
    s_staged_decisions = 0;
    s_staged_finish = false;
    s_staged_selected = false;
    s_staged_pump_off = false;
    s_pump_on_programs = 0;
    s_refuse_heater_renew = false;
    memset(&s_native_request_snapshot, 0,
           sizeof(s_native_request_snapshot));
    s_selected_recipe_valid = 0;
    s_selected_recipe_target_temperature_c = 0.0f;
    s_preinfusion_enabled = 0;
    s_preinfusion_failure_reason = 0;
    s_preinfusion_generation = 0;
    memset(s_preinfusion_shot_id, 0, sizeof(s_preinfusion_shot_id));
    s_fail_terminal_calls = 0;
    s_lifecycle_thermal_close_reason = COFFEE_SHOT_THERMAL_CLOSE_NONE;
    s_control_core_enabled = false;
    s_native_output_owner_claimed = false;
    coffee_control_core_init(&s_control_core);
    memset(&s_temperature_learning_snapshot, 0,
           sizeof(s_temperature_learning_snapshot));
    memset(&s_machine_event_ring, 0, sizeof(s_machine_event_ring));
    s_session_renew_calls = 0;
    s_button_renew_calls = 0;
    s_claim_calls = 0;
    s_program_calls = 0;
    s_owner_renew_calls = 0;
    s_release_calls = 0;
    s_path_program_calls = 0;
    s_refuse_next_path_off = false;
    s_cleaning_handoff_calls = 0;
    s_lifecycle_requests = 0;
    s_lifecycle_admissions = 0;
    s_lifecycle_starts = 0;
    s_lifecycle_stops = 0;
    s_lifecycle_cancels = 0;
    s_lifecycle_terminal_status = 0;
    s_flush_target_calls = 0;
    s_physical_brew_held = false;
    memset(&s_gesture_input, 0, sizeof(s_gesture_input));
    s_flush_target_active = false;
    s_flush_target_accept = true;
    s_plugin_step_calls = 0;
    s_plugin_reset_calls = 0;
    s_last_plugin_extraction_active = 0;
    s_last_plugin_sensor_temperature = 0.0f;
    s_model_feedback_mode = false;
    s_delay_admission_snapshot = false;
    s_bridge_delay_us = 0;
    s_override_plugin_demand = false;
    s_use_real_pid = false;
    s_fail_next_pid_step = false;
    s_plugin_demand = 0.0f;
    s_last_program_origin_us = 0;
    s_last_program_period_us = 0;
    s_last_program_on_us = 0;
    coffee_brew_loader_ops_t ops = {
        .context = &s_input,
        .open = loader_open,
        .symbol = loader_symbol,
        .close = loader_close,
        .preflight = loader_preflight,
        .allocate = loader_allocate,
        .deallocate = loader_deallocate,
    };
    coffee_brew_runtime_host_test_init(&ops);
}

static coffee_brew_algorithm_config_t config(void) {
    coffee_brew_algorithm_config_t value = {0};
    value.abi_version = COFFEE_BREW_ALGORITHM_ABI_VERSION;
    value.struct_bytes = sizeof(value);
    value.target_temperature_c = 94.0f;
    value.kp = 0.2f;
    value.flow_ml_s = 1.0f;
    return value;
}

static coffee_brew_command_result_t command(uint8_t kind,
    coffee_brew_status_t *status) {
    coffee_brew_command_t request = {0};
    request.kind = kind;
    request.owner_id = COFFEE_BREW_OWNER_ID;
    memcpy(request.session_id, TEST_SESSION, sizeof(TEST_SESSION));
    request.config = config();
    return coffee_brew_runtime_command(&request, 100, status);
}

static void fill_input(uint64_t rx_us, uint8_t timer_state) {
    memset(&s_input, 0, sizeof(s_input));
    s_input.now_us = rx_us; /* A frozen cache timestamp; runtime must refresh. */
    s_input.last_gicar_rx_us = rx_us;
    s_input.last_lcc_rx_us = rx_us;
    s_input.sensor_rx_us = rx_us;
    s_input.pump_rx_us = rx_us;
    s_input.valve_rx_us = rx_us;
    s_input.heater_actual_rx_us = rx_us;
    s_input.heater_actual_permille = 1000U;
    s_input.heater_actual_valid = 1U;
    s_input.sensor_temperature_c = 94.0f;
    s_input.steam_mode_known = 1;
    s_input.gicar_known = 1;
    s_input.lcc_known = 1;
    s_input.timer_known = 1;
    s_input.timer_state = timer_state;
}

static void refresh_fresh_sample(uint64_t rx_us) {
    s_input.now_us = rx_us;
    s_input.last_gicar_rx_us = rx_us;
    s_input.last_lcc_rx_us = rx_us;
    s_input.sensor_rx_us = rx_us;
    s_input.heater_actual_rx_us = rx_us;
    s_input.heater_actual_permille = 1000U;
    s_input.heater_actual_valid = 1U;
    s_input.pump_rx_us = rx_us;
    s_input.valve_rx_us = rx_us;
}

static void push_frame_event(uint8_t direction, const uint8_t *frame,
                             uint8_t length) {
    coffee_machine_event_t event = {0};
    event.kind = COFFEE_MACHINE_EVENT_FRAME;
    event.direction = direction;
    event.length = length;
    event.output_length = length;
    event.rx_us = (uint64_t)s_now_us;
    memcpy(event.original, frame, length);
    memcpy(event.output, frame, length);
    assert(coffee_machine_event_ring_push(&s_machine_event_ring, &event));
}

static void push_gicar_event(bool brew, bool steam, bool hot_water) {
    uint8_t frame[18] = {0};
    frame[0] = 0x81U;
    frame[1] = (brew ? 0x08U : 0U) | (steam ? 0x10U : 0U) |
               (hot_water ? 0x20U : 0U);
    frame[8] = 100U;
    unsigned sum = 0;
    for (size_t i = 0; i < 17U; ++i) sum += frame[i];
    frame[17] = (uint8_t)(sum & 0x7fU);
    assert(coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
        frame, sizeof(frame)));
    const bool pressed = coffee_builtin_signal_extract(
        COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, frame) != 0;
    const bool rise = pressed && !s_physical_brew_held;
    if (rise) s_gesture_input.brew_rise_rx_us = (uint64_t)s_now_us;
    s_physical_brew_held = pressed;
    coffee_brew_gesture_observe(&s_gesture_input, pressed, rise,
        !steam && !hot_water && s_input.timer_state != COFFEE_MACHINE_TIMER_SHOT &&
            s_input.timer_state != COFFEE_MACHINE_TIMER_CLEANING,
        (uint64_t)s_now_us);
    s_input.brew_button_rx_us = (uint64_t)s_now_us;
    s_input.brew_rise_rx_us = s_gesture_input.brew_rise_rx_us;
    s_input.brew_gesture_rx_us = s_gesture_input.brew_gesture_rx_us;
    s_input.brew_gesture = s_gesture_input.brew_gesture;
    push_frame_event(COFFEE_DIR_GICAR_TO_LCC, frame, sizeof(frame));
}

static void push_lcc_event(bool pump, bool valve) {
    uint8_t frame[5] = {0};
    frame[0] = 0x80U;
    frame[2] = (pump ? 0x10U : 0U) | (valve ? 0x20U : 0U);
    frame[4] = (uint8_t)((frame[0] + frame[1] + frame[2] + frame[3]) & 0x7fU);
    push_frame_event(COFFEE_DIR_LCC_TO_GICAR, frame, sizeof(frame));
}

static coffee_control_descriptor_t test_control_descriptor(
    coffee_builtin_frame_id_t id) {
    const coffee_builtin_frame_descriptor_t *builtin =
        coffee_builtin_frame_descriptor(id);
    coffee_control_descriptor_t descriptor = {0};
    assert(builtin != NULL);
    descriptor.length = builtin->length;
    descriptor.header = builtin->header;
    descriptor.checksum_start = builtin->checksum_start;
    descriptor.checksum_end = builtin->checksum_end;
    descriptor.checksum_offset = builtin->checksum_offset;
    descriptor.checksum_mask = builtin->checksum_mask;
    descriptor.hold_us = builtin->hold_us;
    memcpy(descriptor.editable_mask, builtin->editable_mask,
           builtin->length);
    return descriptor;
}

static void make_composition_lcc_off(uint8_t frame[5]) {
    coffee_control_descriptor_t descriptor =
        test_control_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    memset(frame, 0, descriptor.length);
    frame[0] = descriptor.header;
    frame[descriptor.checksum_offset] = coffee_protocol_checksum(
        frame, descriptor.checksum_start, descriptor.checksum_end,
        descriptor.checksum_mask);
}

static void make_composition_gicar(bool brew_button, uint8_t frame[18]) {
    coffee_control_descriptor_t descriptor =
        test_control_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    memset(frame, 0, descriptor.length);
    frame[0] = descriptor.header;
    if (brew_button) frame[1] |= 0x08U;
    frame[descriptor.checksum_offset] = coffee_protocol_checksum(
        frame, descriptor.checksum_start, descriptor.checksum_end,
        descriptor.checksum_mask);
}

static bool forward_composition_frame(coffee_direction_t direction,
    const uint8_t *frame, uint8_t length, uint8_t *output,
    coffee_control_event_t *last_event) {
    bool forwarded = false;
    memset(last_event, 0, sizeof(*last_event));
    for (uint8_t i = 0; i < length; ++i) {
        coffee_control_event_t event = {0};
        bool consumed = false;
        bool ready = coffee_control_feed_byte(&s_control_core, direction,
            frame[i], (uint64_t)s_now_us, &event, &consumed);
        if (ready) {
            if (!coffee_control_authorize_event(&s_control_core, &event,
                    (uint64_t)s_now_us) || event.output_length != length)
                return false;
            memcpy(output, event.output, length);
            *last_event = event;
            last_event->tx_succeeded = true;
            coffee_control_complete_event(&s_control_core, last_event);
            forwarded = true;
        }
        if (!ready && !consumed) return false;
        s_now_us += 100;
    }
    return forwarded;
}

static void push_gap_event(uint32_t lost) {
    coffee_machine_event_t event = {0};
    event.kind = COFFEE_MACHINE_EVENT_GAP;
    event.direction = UINT8_MAX;
    event.lost = lost;
    event.rx_us = (uint64_t)s_now_us;
    assert(coffee_machine_event_ring_push(&s_machine_event_ring, &event));
}

static void submit_native_brew_request(void) {
    const uint32_t path_programs_before = s_path_program_calls;
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_path_program_calls > path_programs_before && s_input.pump == 1 &&
           s_input.valve == 1);
}

static void submit_native_brew_request_with_path_renewal(void) {
    const uint32_t path_programs_before = s_path_program_calls;
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();

    for (unsigned index = 0;
         index <= TEST_CLEANING_QUALIFICATION_US / 100000U; ++index) {
        s_now_us += 100000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.timer_state = 2;
        s_input.timer_known = 1;
        s_input.brew_button = 0;
        s_input.brew_rise_rx_us = 0;
        push_gicar_event(false, false, false);
        coffee_brew_runtime_host_test_task_once();
    }
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = 2;
    s_input.timer_known = 1;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_path_program_calls > path_programs_before &&
           s_input.pump == !s_staged_pump_off && s_input.valve == 1);
    assert(s_lifecycle_starts != 0);
}

static void acknowledge_native_path_start(void) {
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_lcc_event(true, true);
    coffee_brew_runtime_host_test_task_once();
}

static void test_idle_session_renewal_and_terminal_expiry(void) {
    s_now_us = 1000000;
    setup_runtime(false);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);

    coffee_brew_runtime_host_test_reset_slot_checks();
    coffee_brew_runtime_host_test_task_once();
    uint32_t ready = 0, take = 0;
    coffee_brew_runtime_host_test_slot_checks(&ready, &take);
    assert(ready == 1 && take == 0); /* Empty task pass is one load, no CAS. */

    for (unsigned i = 0; i < 700; ++i) {
        s_now_us += 100000;
        coffee_brew_runtime_host_test_task_once();
    }
    coffee_brew_runtime_status(&status);
    assert(status.armed == 1);
    assert(s_session_renew_calls >= 3);
    assert((uint64_t)s_now_us < s_session_expiry_us);

    s_force_expired = true;
    s_now_us += 20000000;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.armed == 0);
    assert(strcmp(status.reason, "session_expired") == 0);
    uint32_t renew_after_expiry = s_session_renew_calls;
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_FAILED);
    coffee_brew_runtime_status(&status);
    assert(status.armed == 0 && status.command_result == -5);
    assert(s_session_renew_calls == renew_after_expiry);
}

static void test_event_backlog_keeps_original_request_lifecycle(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, 2);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    const uint32_t path_programs = s_path_program_calls;

    /* Preserve the rising edge while the existing ring reader has >16 frames. */
    push_gicar_event(false, false, false);
    push_gicar_event(true, false, false);
    for (unsigned i = 0; i < 15; ++i) push_lcc_event(false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_requests == 0 && s_lifecycle_admissions == 0 &&
           s_lifecycle_starts == 0 && s_path_program_calls == path_programs);
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "machine_event_backlog") == 0);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = 2;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_requests == 1 && s_lifecycle_admissions == 1 &&
           s_path_program_calls == path_programs + 1U &&
           s_input.pump && s_input.valve);
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = 2;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_starts == 1);
}

static void test_cached_signal_timestamps_age_in_runtime(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us - 1000, 2);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 501000;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "stale_gicar") == 0);
    assert(status.sensor_age_ms == 502);

    s_input.last_gicar_rx_us = (uint64_t)s_now_us;
    s_input.last_lcc_rx_us = (uint64_t)s_now_us;
    s_input.pump_rx_us = (uint64_t)s_now_us;
    s_input.valve_rx_us = (uint64_t)s_now_us;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "stale_temperature") == 0);

    s_input.sensor_rx_us = (uint64_t)s_now_us;
    s_input.last_lcc_rx_us = (uint64_t)s_now_us - 500001;
    s_input.pump_rx_us = (uint64_t)s_now_us - 500001;
    s_input.valve_rx_us = (uint64_t)s_now_us - 500001;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "stale_lcc") == 0);
}

static void test_cancelled_loading_request_never_starts_late(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.sensor_temperature_c = 80.0f;
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    const uint64_t requested_us = (uint64_t)s_now_us;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 0;
    s_input.brew_rise_rx_us = 0;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_admissions == 1 && s_lifecycle_starts == 0 &&
           !s_input.pump && !s_input.valve);
    coffee_brew_runtime_status(&status);
    assert(status.loading.requested_us == requested_us &&
           status.loading.initial_c == status.loading.projected_c &&
           status.loading.projected_c < status.loading.target_c &&
           fabsf(status.loading.target_c - 94.0f) < .001f);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_cancels == 1 && s_lifecycle_starts == 0 &&
           !s_input.pump && !s_input.valve);
    coffee_brew_status_t stopped = {0};
    coffee_brew_runtime_status(&stopped);
    assert(strcmp(stopped.last_stop.reason, "brew_request_cancelled") == 0 &&
           stopped.last_stop.monotonic_us == (uint64_t)s_now_us &&
           stopped.last_stop.requested_monotonic_us == requested_us &&
           stopped.last_stop.recorder_started == 0U);
    const coffee_brew_last_stop_t last_stop = stopped.last_stop;

    for (unsigned index = 0; index < 250; ++index) {
        s_now_us += 100000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.sensor_temperature_c = 110.0f;
        s_input.brew_button = 0;
        s_input.brew_rise_rx_us = 0;
        push_gicar_event(false, false, false);
        coffee_brew_runtime_host_test_task_once();
    }
    assert(s_lifecycle_starts == 0 && !s_input.pump && !s_input.valve);
    coffee_brew_runtime_status(&stopped);
    assert(memcmp(&stopped.last_stop, &last_stop, sizeof(last_stop)) == 0);

    submit_native_brew_request_with_path_renewal();
    acknowledge_native_path_start();
    coffee_brew_runtime_status(&stopped);
    assert(s_lifecycle_starts == 1U && s_input.pump && s_input.valve &&
           memcmp(&stopped.last_stop, &last_stop, sizeof(last_stop)) == 0);
}

static void test_loading_completion_skips_cached_real_pid_sample(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    s_use_real_pid = true;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.sensor_temperature_c = 80.0f;
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 0;
    s_input.brew_rise_rx_us = 0;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_admissions == 1U && s_lifecycle_starts == 0U &&
           s_plugin_step_calls != 0U && !s_input.pump && !s_input.valve);

    coffee_brew_runtime_status(&status);
    const float initial_c = status.loading.initial_c;
    const uint64_t cached_sample_rx_us = s_input.sensor_rx_us;
    const uint32_t steps_before_loading_end = s_plugin_step_calls;
    const uint32_t resets_before_loading_end = s_plugin_reset_calls;
    /* Move the already-admitted fixture's loading threshold below the current
     * projection so the next cycle crosses the existing completion branch. */
    s_native_request_snapshot.target_temperature_c = 1.0f;
    s_now_us += 100000; /* Let the owner advance while the sensor sample is cached. */
    coffee_brew_runtime_host_test_task_once();
    assert(s_input.sensor_rx_us == cached_sample_rx_us &&
           s_plugin_step_calls == steps_before_loading_end);

    s_now_us += 100000;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.loading.initial_c == initial_c &&
           status.loading.projected_c >= status.loading.target_c);
    assert(s_input.sensor_rx_us == cached_sample_rx_us &&
           s_plugin_step_calls == steps_before_loading_end &&
           s_plugin_reset_calls == resets_before_loading_end &&
           s_lifecycle_cancels == 0U && s_lifecycle_stops == 0U &&
           s_input.pump && s_input.valve && status.armed && status.engaged);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_lcc_event(true, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps_before_loading_end + 1U &&
           s_lifecycle_starts == 1U && s_lifecycle_cancels == 0U &&
           status.armed && status.engaged);
}

static void test_thermal_history_retains_delay_grid_at_10ms_cycles(void) {
    start_controlled_shot();
    size_t state_bytes = 0, history_bytes = 0;
    uint16_t history_capacity = 0;
    coffee_brew_runtime_host_test_thermal_resources(
        &state_bytes, &history_bytes, &history_capacity);
    assert(state_bytes == 5320U && history_capacity == 320U &&
           history_bytes == 5120U);
    printf("THERMAL_MODEL_RESOURCE state_bytes=%zu history_bytes=%zu "
           "history_slots=%u projection_cache_ms=100\n",
        state_bytes, history_bytes, history_capacity);
    const uint64_t start_us = (uint64_t)s_now_us;
    for (unsigned index = 0; index < 3400; ++index) {
        s_now_us += 10000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.heater_actual_permille =
            (s_now_us - (int64_t)start_us < 20000000) ? 300U : 800U;
        coffee_brew_runtime_host_test_task_once();
    }
    uint16_t count = 0;
    uint64_t oldest = 0, newest = 0, planned_end = 0;
    float heater = 0.0f, water = 0.0f, raw = 0.0f;
    uint8_t horizon_latched = 0, loading = 1;
    coffee_brew_runtime_host_test_thermal_history(&count, &oldest, &newest,
        0U, &heater, &water, &raw, &planned_end,
        &horizon_latched, &loading);
    coffee_brew_runtime_host_test_thermal_history(&count, &oldest, &newest,
        newest - 17470600ULL, &heater, &water, &raw, &planned_end,
        &horizon_latched, &loading);
    assert(count == 320 && newest > oldest &&
           newest - oldest >= 31800000ULL);
    assert(fabsf(heater - 0.3f) < 0.02f && fabsf(water - 1.3f) < 0.02f);
    assert(fabsf(raw - 94.0f) < 0.1f && !loading &&
           !horizon_latched && planned_end != 0);
    float exact_boundary_heater = 0.0f;
    coffee_brew_runtime_host_test_thermal_history(NULL, NULL, NULL,
        newest, &exact_boundary_heater, NULL, NULL, NULL, NULL, NULL);
    assert(fabsf(exact_boundary_heater - 0.8f) < 0.02f);
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_stops == 1 &&
           s_lifecycle_terminal_status == COFFEE_SHOT_COMPLETE);
    assert(strcmp(s_lifecycle_reason, "manual_stop") == 0);
    s_now_us += 10000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 0;
    s_input.brew_rise_rx_us = 0;
    coffee_brew_runtime_host_test_task_once();
    uint16_t retained_count = 0;
    float retained_raw = 0.0f;
    coffee_brew_runtime_host_test_thermal_history(&retained_count, NULL,
        NULL, 0U, NULL, NULL, &retained_raw, NULL, NULL, NULL);
    assert(retained_count == 320 && fabsf(retained_raw - 94.0f) < 0.1f);
}

static void test_ramp_horizon_latches_once_from_recipe_flow_target(void) {
    start_controlled_shot();
    const uint64_t ramp_at = (uint64_t)s_now_us + 100000U;
    s_native_request_snapshot.flow_ramp_complete = 1U;
    s_native_request_snapshot.flow_ramp_complete_us = ramp_at;
    s_native_request_snapshot.target_flow_g_s = 1.2f;
    s_shot_live.has_last_weight_delta = 1U;
    s_shot_live.last_weight_delta_cg = 2500;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    uint64_t first_end = 0;
    uint8_t latched = 0;
    coffee_brew_runtime_host_test_thermal_history(NULL, NULL, NULL,
        0U, NULL, NULL, NULL, &first_end, &latched, NULL);
    assert(latched && first_end == ramp_at + 9166666ULL);

    s_native_request_snapshot.target_flow_g_s = 4.0f;
    s_native_request_snapshot.flow_ramp_complete_us = ramp_at + 5000000ULL;
    s_shot_live.last_weight_delta_cg = 3500;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    uint64_t second_end = 0;
    coffee_brew_runtime_host_test_thermal_history(NULL, NULL, NULL,
        0U, NULL, NULL, NULL, &second_end, &latched, NULL);
    assert(latched && second_end == first_end);
}

static void test_learned_model_is_frozen_then_promoted_between_requests(void) {
    start_controlled_shot();
    float gain_before = 0.0f;
    uint32_t delay_before = 0;
    coffee_brew_runtime_host_test_thermal_parameters(&gain_before,
        &delay_before);
    assert(fabsf(gain_before - 0.8474f) < 0.0001f &&
           delay_before == 17470600U);

    s_temperature_learning_snapshot.thermal_model_available = 1U;
    s_temperature_learning_snapshot.heater_gain_micro_c_s = 900000U;
    s_temperature_learning_snapshot.heater_delay_ms = 0U;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    float frozen_gain = 0.0f;
    uint32_t frozen_delay = UINT32_MAX;
    coffee_brew_runtime_host_test_thermal_parameters(&frozen_gain,
        &frozen_delay);
    assert(fabsf(frozen_gain - 0.8474f) < 0.0001f &&
           frozen_delay == 17470600U);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_terminal_status == COFFEE_SHOT_COMPLETE);
    submit_native_brew_request();
    acknowledge_native_path_start();
    float promoted_gain = 0.0f;
    uint32_t promoted_delay = UINT32_MAX;
    coffee_brew_runtime_host_test_thermal_parameters(&promoted_gain,
        &promoted_delay);
    assert(fabsf(promoted_gain - 0.9f) < 0.0001f && promoted_delay == 0U);
}

static void test_post_cup_reported_flow_drives_actual_water_history(void) {
    start_controlled_shot();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_shot_live.has_cup_onset = 1U;
    s_shot_live.cup_onset_us = (uint64_t)s_now_us - 1000U;
    s_input.reported_output_flow_valid = 1U;
    s_input.reported_output_flow_rx_us = (uint64_t)s_now_us;
    s_input.reported_output_flow_cg_s = 250;
    coffee_brew_runtime_host_test_task_once();
    for (unsigned index = 0; index < 10; ++index) {
        s_now_us += 10000;
        refresh_fresh_sample((uint64_t)s_now_us);
        coffee_brew_runtime_host_test_task_once();
    }
    uint64_t newest = 0;
    float water = 0.0f;
    coffee_brew_runtime_host_test_thermal_history(NULL, NULL, &newest,
        0U, NULL, NULL, NULL, NULL, NULL, NULL);
    coffee_brew_runtime_host_test_thermal_history(NULL, NULL, NULL,
        newest, NULL, &water, NULL, NULL, NULL, NULL);
    assert(fabsf(water - 2.5f) < 0.01f);
}

static float fit_test_delayed_water(const float *water, uint32_t index,
                                    float delay_s) {
    const float time_s = (float)index - delay_s;
    if (time_s <= 0.0f) return water[0];
    const uint32_t before = (uint32_t)floorf(time_s);
    if (before >= 119U) return water[119U];
    const float fraction = time_s - (float)before;
    return water[before] + (water[before + 1U] - water[before]) * fraction;
}

static void test_one_trace_fit_recovers_known_gain_and_delay(void) {
    float heater[120] = {};
    float water[120] = {};
    float temperature[120] = {};
    uint32_t excitation = 0x13579bdfU;
    for (uint32_t index = 0; index < 120U; ++index) {
        water[index] = index < 60U ? 0.0f : 1.3f;
        if (index < 30U) {
            heater[index] = 0.4f;
        } else {
            excitation = excitation * 1664525U + 1013904223U;
            heater[index] = 0.15f +
                (float)((excitation >> 24) & 0xffU) / 255.0f * 0.8f;
        }
    }
    float heater_lag = 0.4f;
    float water_lag = 0.0f;
    float raw_temperature = 94.0f;
    const float heater_a = expf(-1.0f / 18.4408f);
    const float water_a = expf(-1.0f / 19.6286f);
    for (uint32_t index = 0; index < 120U; ++index) {
        const float delayed_heater = index >= 17U ? heater[index - 17U] : 0.4f;
        const float delayed_water = fit_test_delayed_water(water, index, 7.344f);
        heater_lag = heater_a * heater_lag +
            (1.0f - heater_a) * delayed_heater;
        water_lag = water_a * water_lag +
            (1.0f - water_a) * delayed_water;
        const float cooling = expf(-4.18f / 998.2186313f * water_lag);
        raw_temperature = 22.0f + (raw_temperature - 22.0f) * cooling +
            0.8474f * (heater_lag - 0.0389380531f);
        temperature[index] = raw_temperature;
    }

    coffee_temperature_model_fit_t best = {};
    uint32_t second_rmse = UINT32_MAX;
    for (uint32_t delay_ms = 0; delay_ms <= 30000U; delay_ms += 1000U) {
        coffee_temperature_model_fit_workspace_t workspace = {};
        coffee_temperature_model_fit_reset(&workspace, delay_ms, 31000000ULL);
        for (uint32_t index = 0; index < 120U; ++index) {
            coffee_shot_thermal_sample_t sample = {};
            sample.phase = index < 30U ? COFFEE_SHOT_THERMAL_PRE_CONTEXT :
                index < 60U ? COFFEE_SHOT_THERMAL_LOADING :
                              COFFEE_SHOT_THERMAL_EXTRACTION;
            sample.sensor_temperature_valid = 1U;
            sample.display_offset_valid = 1U;
            sample.sensor_temperature_milli_c =
                (int32_t)lrintf(temperature[index] * 1000.0f);
            sample.heater_actual_valid = 1U;
            sample.heater_actual_permille =
                (int32_t)lrintf(heater[index] * 1000.0f);
            sample.heater_request_valid = index >= 30U;
            sample.heater_owner_id = index >= 30U ?
                COFFEE_BREW_OWNER_ID : 0U;
            sample.heater_request_permille =
                (int32_t)lrintf(heater[index] * 1000.0f);
            sample.water_load_valid = 1U;
            sample.water_load_milli_g_s =
                (int32_t)lrintf(water[index] * 1000.0f);
            coffee_temperature_model_fit_observe(&workspace,
                1000000ULL + (uint64_t)index * 1000000ULL, &sample);
        }
        coffee_temperature_model_fit_t candidate = {};
        if (coffee_temperature_model_fit_finish(&workspace, &candidate)) {
            if (best.reason != COFFEE_THERMAL_FIT_ACCEPTED ||
                candidate.rmse_milli_c < best.rmse_milli_c) {
                if (best.reason == COFFEE_THERMAL_FIT_ACCEPTED)
                    second_rmse = best.rmse_milli_c;
                best = candidate;
            } else if ((uint32_t)candidate.rmse_milli_c < second_rmse) {
                second_rmse = (uint32_t)candidate.rmse_milli_c;
            }
        }
    }
    assert(best.reason == COFFEE_THERMAL_FIT_ACCEPTED);
    assert(best.heater_delay_ms >= 16000U &&
           best.heater_delay_ms <= 18000U);
    assert(best.heater_gain_micro_c_s > 760000U &&
           best.heater_gain_micro_c_s < 930000U);
    assert(best.support_count > 2U && (second_rmse == UINT32_MAX ||
           second_rmse > (uint32_t)best.rmse_milli_c + 1U));

    coffee_temperature_model_fit_workspace_t missing_workspace = {};
    coffee_temperature_model_fit_reset(&missing_workspace, 17000U, 31000000ULL);
    for (uint32_t index = 0; index < 120U; ++index) {
        coffee_shot_thermal_sample_t sample = {};
        sample.phase = index < 30U ? COFFEE_SHOT_THERMAL_PRE_CONTEXT :
            index < 60U ? COFFEE_SHOT_THERMAL_LOADING :
                          COFFEE_SHOT_THERMAL_EXTRACTION;
        sample.sensor_temperature_valid = 1U;
        sample.display_offset_valid = 1U;
        sample.sensor_temperature_milli_c =
            (int32_t)lrintf(temperature[index] * 1000.0f);
        sample.heater_actual_valid = 1U;
        sample.heater_actual_permille =
            (int32_t)lrintf(heater[index] * 1000.0f);
        sample.heater_request_valid = index >= 30U;
        sample.heater_owner_id = index >= 30U ?
            COFFEE_BREW_OWNER_ID : 0U;
        sample.heater_request_permille = 500;
        sample.water_load_valid = 1U;
        sample.water_load_milli_g_s =
            (int32_t)lrintf(water[index] * 1000.0f);
        if (index == 60U) sample.lost_before = 1U;
        coffee_temperature_model_fit_observe(&missing_workspace,
            1000000ULL + (uint64_t)index * 1000000ULL, &sample);
    }
    coffee_temperature_model_fit_t missing_fit = {};
    assert(!coffee_temperature_model_fit_finish(&missing_workspace,
        &missing_fit));
    assert(missing_fit.reason == COFFEE_THERMAL_FIT_MISSING_INPUT);
}

static void test_disarm_and_post_step_epoch_rejection(void) {
    s_now_us = 1000000;
    setup_runtime(false);
    coffee_brew_status_t status = {0};
    uint32_t ready = 0, take = 0;
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_reset_slot_checks();
    assert(command(COFFEE_BREW_CMD_DISARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_slot_checks(&ready, &take);
    assert(ready == 1 && take == 1);
    coffee_brew_runtime_status(&status);
    assert(status.armed == 0);
    coffee_brew_runtime_revoke(TEST_SESSION, "explicit_close", "test_cleanup");
    coffee_brew_revocation_t revocation = {0};
    coffee_brew_runtime_revocation(&revocation);
    assert(revocation.count == 0);
    uint32_t renews = s_session_renew_calls;
    s_now_us += 70000000;
    coffee_brew_runtime_host_test_task_once();
    assert(s_session_renew_calls == renews);

    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us - 1000, 2);
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    submit_native_brew_request();
    s_revoke_on_step = true;
    uint32_t epoch = coffee_brew_runtime_epoch();
    acknowledge_native_path_start();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == 1 && s_claim_calls == 1);
    assert(status.armed == 0);
    assert(strcmp(status.reason, "session_revoked") == 0);
    assert(status.total_demand == 0.0f);
    assert(s_program_calls == 0);
    coffee_brew_runtime_revocation(&revocation);
    assert(revocation.count == 1);
    assert(revocation.epoch == epoch);
    assert(revocation.monotonic_us == (uint64_t)s_now_us);
    assert(strcmp(revocation.session_id, TEST_SESSION) == 0);
    assert(strcmp(revocation.reason, "test_policy_cancel") == 0);
    assert(strcmp(revocation.source,
                  "test_brew_runtime_cycle.plugin_step") == 0);
    coffee_brew_revocation_t original = revocation;
    coffee_brew_runtime_revoke(TEST_SESSION, "explicit_close", "test_cleanup");
    coffee_brew_runtime_revocation(&revocation);
    assert(memcmp(&original, &revocation, sizeof(original)) == 0);
    assert(coffee_brew_runtime_epoch() == epoch + 1U);

    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_revocation(&revocation);
    assert(memcmp(&original, &revocation, sizeof(original)) == 0);
    coffee_brew_runtime_revoke("another-session", "explicit_close", "test_cleanup");
    assert(coffee_brew_runtime_epoch() == epoch + 1U);
    s_now_us += 1000;
    coffee_brew_runtime_revoke(TEST_SESSION, "uart_stopped",
                              "coffee_uart.request_workers_stop");
    coffee_brew_runtime_revocation(&revocation);
    assert(revocation.count == 2);
    assert(revocation.epoch == epoch + 1U);
    assert(revocation.monotonic_us == (uint64_t)s_now_us);
    assert(strcmp(revocation.reason, "uart_stopped") == 0);
    assert(strcmp(revocation.source,
                  "coffee_uart.request_workers_stop") == 0);
}

static void start_controlled_shot(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us - 1000U, 2);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();

    submit_native_brew_request();
    acknowledge_native_path_start();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 1 && s_plugin_step_calls == 1 &&
           s_lifecycle_requests == 1 && s_lifecycle_admissions == 1 &&
           s_lifecycle_starts == 1);
}

static void start_real_pid_shot(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    s_use_real_pid = true;
    fill_input((uint64_t)s_now_us - 1000U, 2);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    submit_native_brew_request();
    acknowledge_native_path_start();
    coffee_brew_runtime_status(&status);
    assert(status.armed && status.engaged && s_plugin_step_calls != 0U &&
           s_lifecycle_requests == 1U && s_lifecycle_admissions == 1U &&
           s_lifecycle_starts == 1U);
}

static void test_cleaning_handoff_with_water_held(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, 2);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_requests == 0 && s_lifecycle_starts == 0);

    // The original Water edge can reach the ring before the input snapshot
    // publishes the cleaning latch.
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.brew_button = 1;
    push_gicar_event(true, false, true);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_cancels == 0 && s_cleaning_handoff_calls == 0 &&
           !s_input.pump && !s_input.valve);

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_CLEANING);
    s_input.brew_button = 1;
    s_input.hot_water_button = 1;
    push_gicar_event(true, false, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 0 && s_lifecycle_starts == 0 &&
           s_lifecycle_requests == 0 && s_lifecycle_cancels == 0 &&
           s_cleaning_handoff_calls == 1);
    coffee_brew_runtime_host_test_task_once();
    assert(s_cleaning_handoff_calls == 1);
}

static void run_ready_button_input(uint64_t at_us, bool pressed,
                                   uint64_t brew_rise_us) {
    s_now_us = (int64_t)at_us;
    fill_input(at_us, COFFEE_MACHINE_TIMER_READY);
    s_input.brew_button = pressed ? 1U : 0U;
    s_input.brew_button_rx_us = at_us;
    s_input.brew_rise_rx_us = brew_rise_us;
    push_gicar_event(pressed, false, false);
    coffee_brew_runtime_host_test_task_once();
}

static void assert_forwarded_path_bits(uint8_t expected) {
    uint8_t lcc[5] = {}, forwarded[5] = {};
    coffee_control_event_t event = {0};
    make_composition_lcc_off(lcc);
    if (expected != 0U) {
        assert(forward_composition_frame(COFFEE_DIR_LCC_TO_GICAR, lcc,
            sizeof(lcc), forwarded, &event));
    } else {
        assert(!s_native_output_owner_claimed);
        for (uint8_t i = 0; i < sizeof(lcc); ++i) {
            coffee_control_event_t raw = {0};
            bool consumed = false;
            assert(coffee_control_feed_byte(&s_control_core,
                COFFEE_DIR_LCC_TO_GICAR, lcc[i], (uint64_t)s_now_us,
                &raw, &consumed));
            assert(consumed && !raw.control_action &&
                   raw.output_length == 1U);
            forwarded[i] = raw.output[0];
            s_now_us += 100U;
        }
    }
    assert((forwarded[2] & 0x30U) == expected);
    if (expected == 0U)
        assert(memcmp(lcc, forwarded, sizeof(lcc)) == 0);
}

static void test_ready_hold_flush_releases_and_rearms_tap_and_hold(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_control_core_enabled = true;
    assert(coffee_control_open_with_role(&s_control_core, TEST_SESSION,
        "runtime-test", "profile-test", 7U, (uint64_t)s_now_us,
        60000U, true) == COFFEE_CONTROL_OK);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) ==
           COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();

    const uint64_t first_press_us = (uint64_t)s_now_us + 100000U;
    run_ready_button_input(first_press_us, true, first_press_us);
    assert(s_lifecycle_requests == 0U && s_lifecycle_admissions == 0U &&
           s_lifecycle_starts == 0U && !s_flush_target_active &&
           !s_input.pump && !s_input.valve);
    for (unsigned index = 1U; index <= 5U; ++index)
        run_ready_button_input(first_press_us + index * 200000U, true,
            first_press_us);
    assert(s_flush_target_active && s_flush_target_calls == 1U &&
           s_lifecycle_requests == 0U && s_lifecycle_admissions == 0U &&
           s_lifecycle_starts == 0U && s_lifecycle_cancels == 0U &&
           s_input.pump && s_input.valve);
    coffee_brew_runtime_status(&status);
    assert(status.brew_path_flushing);
    assert_forwarded_path_bits(0x30U);

    run_ready_button_input(first_press_us + TEST_CLEANING_QUALIFICATION_US +
        100000U, false, first_press_us);
    assert(!s_flush_target_active && s_flush_target_calls == 2U &&
           !s_input.pump && !s_input.valve &&
           !s_native_output_owner_claimed);
    coffee_brew_runtime_status(&status);
    assert(!status.brew_path_flushing);
    assert_forwarded_path_bits(0U);

    const uint64_t tap_press_us = first_press_us +
        TEST_CLEANING_QUALIFICATION_US + 200000U;
    run_ready_button_input(tap_press_us, true, tap_press_us);
    assert(s_lifecycle_requests == 0U && !s_flush_target_active);
    run_ready_button_input(tap_press_us + 100000U, false, tap_press_us);
    assert(s_lifecycle_requests == 1U && s_lifecycle_admissions == 1U &&
           s_lifecycle_starts == 0U && !s_flush_target_active &&
           s_input.pump && s_input.valve);
    assert_forwarded_path_bits(0x30U);

    const uint64_t tap_path_seen_us = tap_press_us + 200000U;
    s_now_us = (int64_t)tap_path_seen_us;
    refresh_fresh_sample(tap_path_seen_us);
    push_lcc_event(true, true);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_starts == 1U && s_input.pump && s_input.valve);

    const uint64_t stop_press_us = tap_path_seen_us + 100000U;
    run_ready_button_input(stop_press_us, true, stop_press_us);
    assert(s_lifecycle_stops == 1U && !s_input.pump && !s_input.valve &&
           !s_flush_target_active);
    run_ready_button_input(stop_press_us + 100000U, false, stop_press_us);

    const uint64_t next_hold_us = stop_press_us + 200000U;
    run_ready_button_input(next_hold_us, true, next_hold_us);
    for (unsigned index = 1U; index <= 5U; ++index)
        run_ready_button_input(next_hold_us + index * 200000U, true,
            next_hold_us);
    assert(s_flush_target_active && s_flush_target_calls == 3U &&
           s_lifecycle_requests == 1U && s_lifecycle_admissions == 1U &&
           s_lifecycle_starts == 1U && s_lifecycle_cancels == 0U &&
           s_input.pump && s_input.valve);
    assert_forwarded_path_bits(0x30U);
    run_ready_button_input(next_hold_us + TEST_CLEANING_QUALIFICATION_US +
        100000U, false, next_hold_us);
    assert(!s_flush_target_active && s_flush_target_calls == 4U &&
           !s_input.pump && !s_input.valve &&
           !s_native_output_owner_claimed);
    assert_forwarded_path_bits(0U);

    // If the control task only sees the end of a long hold, it cannot flush
    // an already released button or reinterpret the hold as a short tap.
    const uint64_t late_release_press_us = next_hold_us + 1300000U;
    run_ready_button_input(late_release_press_us, true, late_release_press_us);
    for (unsigned index = 1U; index < 5U; ++index)
        run_ready_button_input(late_release_press_us + index * 200000U, true,
            late_release_press_us);
    run_ready_button_input(late_release_press_us + 1100000U, false,
        late_release_press_us);
    coffee_brew_runtime_status(&status);
    assert(status.armed);
    assert(s_lifecycle_requests == 1U && s_lifecycle_admissions == 1U &&
           s_lifecycle_starts == 1U && !s_flush_target_active &&
           !s_input.pump && !s_input.valve);

    // A short press and release may both land between control passes.
    // Admit it on this pass, then load the pinned temperature target.
    const uint64_t batched_press_us = late_release_press_us + 1300000U;
    s_now_us = (int64_t)batched_press_us;
    fill_input(batched_press_us, COFFEE_MACHINE_TIMER_READY);
    s_input.brew_rise_rx_us = batched_press_us;
    push_gicar_event(true, false, false);
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.sensor_temperature_c = 80.0f;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_requests == 2U && s_lifecycle_admissions == 2U &&
           s_lifecycle_starts == 1U && !s_input.pump && !s_input.valve);
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    assert(!s_input.pump && !s_input.valve && s_lifecycle_starts == 1U);
}

static void test_native_manual_stop_ends_owned_path(void) {
    start_controlled_shot();
    const uint64_t requested_us = s_native_request_snapshot.requested_us;
    const uint32_t steps_before = s_plugin_step_calls;
    const uint32_t programs_before = s_program_calls;
    for (unsigned index = 0; index < 10; ++index) {
        s_now_us += 100000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.timer_state = 4;
        s_input.brew_button = 0;
        push_gicar_event(false, false, false);
        coffee_brew_runtime_host_test_task_once();
        coffee_brew_status_t status = {0};
        coffee_brew_runtime_status(&status);
        assert(status.engaged == 1);
    }
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    s_fail_terminal_calls = 1;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t stopped = {0};
    coffee_brew_runtime_status(&stopped);
    assert(stopped.engaged == 0 && s_release_calls == 1 &&
           s_input.pump == 0 &&
           s_input.valve == 0 &&
           strcmp(stopped.reason, "manual_stop") == 0);
    assert(strcmp(stopped.last_stop.reason, "manual_stop") == 0 &&
           stopped.last_stop.monotonic_us == (uint64_t)s_now_us &&
           stopped.last_stop.requested_monotonic_us == requested_us &&
           stopped.last_stop.recorder_started == 1U);
    const coffee_brew_last_stop_t last_stop = stopped.last_stop;
    assert(s_lifecycle_stops == 0);
    assert(s_plugin_step_calls == steps_before + 10U &&
           s_program_calls >= programs_before);
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_stops == 1 &&
           s_lifecycle_terminal_status == COFFEE_SHOT_COMPLETE);
    coffee_brew_runtime_status(&stopped);
    assert(memcmp(&stopped.last_stop, &last_stop, sizeof(last_stop)) == 0);

    submit_native_brew_request_with_path_renewal();
    acknowledge_native_path_start();
    coffee_brew_runtime_status(&stopped);
    assert(s_lifecycle_starts == 2U && s_input.pump && s_input.valve &&
           memcmp(&stopped.last_stop, &last_stop, sizeof(last_stop)) == 0);
    const uint64_t next_requested_us = s_native_request_snapshot.requested_us;
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&stopped);
    assert(strcmp(stopped.last_stop.reason, "manual_stop") == 0 &&
           stopped.last_stop.monotonic_us == (uint64_t)s_now_us &&
           stopped.last_stop.requested_monotonic_us == next_requested_us &&
           stopped.last_stop.recorder_started == 1U);
}

static void test_timing_gap_and_module_error_recover_for_next_shot(void) {
    start_real_pid_shot();
    coffee_brew_status_t status = {0};
    coffee_brew_runtime_status(&status);
    const uint32_t command_id = status.command_id;
    const uint32_t stops_before = s_lifecycle_stops;
    const uint32_t cancels_before = s_lifecycle_cancels;
    const uint32_t releases_before = s_release_calls;
    uint32_t steps = s_plugin_step_calls;
    uint32_t resets = s_plugin_reset_calls;

    s_now_us += 600000U; /* A fresh sample 100 ms beyond the PID timing limit. */
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 1U &&
           s_plugin_reset_calls > resets && status.armed && status.engaged &&
           s_lifecycle_stops == stops_before &&
           s_lifecycle_cancels == cancels_before &&
           s_release_calls == releases_before);

    steps = s_plugin_step_calls;
    resets = s_plugin_reset_calls;
    s_fail_next_pid_step = true;
    s_now_us += 100000U;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(!s_fail_next_pid_step && s_plugin_step_calls == steps + 1U &&
           s_plugin_reset_calls > resets && status.armed && status.engaged &&
           status.total_demand == 0.0f &&
           s_lifecycle_stops == stops_before &&
           s_lifecycle_cancels == cancels_before &&
           s_release_calls == releases_before);

    s_now_us += 100000U;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 2U && status.armed && status.engaged &&
           status.command_id == command_id &&
           s_lifecycle_stops == stops_before &&
           s_lifecycle_cancels == cancels_before &&
           s_release_calls == releases_before);

    s_now_us += 100000U;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.brew_button = 1U;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    s_now_us += 100000U;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    const uint32_t starts_before = s_lifecycle_starts;
    submit_native_brew_request();
    acknowledge_native_path_start();
    coffee_brew_runtime_status(&status);
    assert(s_lifecycle_starts == starts_before + 1U &&
           status.armed && status.engaged && status.command_id == command_id &&
           s_lifecycle_cancels == cancels_before);
}

static void test_native_preinfusion_bloom_resume_manual_and_fault_stop_compose(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, 2);
    s_control_core_enabled = true;
    assert(coffee_control_open_with_role(&s_control_core, TEST_SESSION, "runtime-test",
        "profile-test", 7U, (uint64_t)s_now_us, 60000U, true) ==
        COFFEE_CONTROL_OK);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) ==
           COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();

    /* A captured brew request is admitted through the native path owner. */
    assert(!s_native_output_owner_claimed);
    uint32_t prime_generation = 0;
    assert(coffee_control_startup_prime_claim(&s_control_core,
        (uint64_t)s_now_us, 1000000U, &prime_generation) == COFFEE_CONTROL_OK);
    assert(coffee_control_startup_prime_start(&s_control_core,
        prime_generation, (uint64_t)s_now_us, 100000U) == COFFEE_CONTROL_OK);
    coffee_brew_runtime_host_test_task_once();
    assert(s_control_core.startup_prime.active && !s_native_output_owner_claimed);
    (void)coffee_control_startup_prime_release(&s_control_core,
        prime_generation, (uint64_t)s_now_us, false);
    assert(!s_control_core.startup_prime.active);
    submit_native_brew_request_with_path_renewal();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_starts == 1 && s_input.pump && s_input.valve);
    snprintf(s_shot_live.shot_id, sizeof(s_shot_live.shot_id), "manual-shot");
    s_shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    s_preinfusion_enabled = 1;
    s_preinfusion_generation = 1;
    snprintf(s_preinfusion_shot_id, sizeof(s_preinfusion_shot_id),
             "manual-shot");
    assert(coffee_uart_preinfusion_update("manual-shot", 1U, true, false));

    uint8_t lcc[5], forwarded_lcc[5];
    coffee_control_event_t event = {0};
    make_composition_lcc_off(lcc);
    assert(forward_composition_frame(COFFEE_DIR_LCC_TO_GICAR, lcc,
        sizeof(lcc), forwarded_lcc, &event));
    assert((event.original[2] & 0x30U) == 0);
    assert((forwarded_lcc[2] & 0x30U) == 0x20U);

    assert(coffee_uart_preinfusion_update("manual-shot", 1U, true, true));
    assert(forward_composition_frame(COFFEE_DIR_LCC_TO_GICAR, lcc,
        sizeof(lcc), forwarded_lcc, &event));
    assert((forwarded_lcc[2] & 0x30U) == 0x30U);

    /* Manual stop releases the native path and is a complete terminal shot. */
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_terminal_status == COFFEE_SHOT_COMPLETE);
    assert(!s_input.pump && !s_input.valve);
    assert(forward_composition_frame(COFFEE_DIR_LCC_TO_GICAR, lcc,
        sizeof(lcc), forwarded_lcc, &event));
    assert((forwarded_lcc[2] & 0x30U) == 0);
    uint8_t gicar[18], forwarded_gicar[18];
    make_composition_gicar(false, gicar);
    assert(forward_composition_frame(COFFEE_DIR_GICAR_TO_LCC, gicar,
        sizeof(gicar), forwarded_gicar, &event));
    assert((forwarded_gicar[1] & 0x08U) == 0 && !event.preinfusion_stop);

    /* A later preinfusion fault stops the new native request, with no stock
     * brew-button edge and an interrupted terminal status. */
    submit_native_brew_request_with_path_renewal();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_starts == 2 && s_input.pump && s_input.valve);
    memcpy(s_shot_live.shot_id, s_native_request_snapshot.shot_id, sizeof(s_shot_live.shot_id));
    s_shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    s_preinfusion_generation = 2;
    memcpy(s_preinfusion_shot_id, s_native_request_snapshot.shot_id, sizeof(s_preinfusion_shot_id));
    assert(coffee_uart_preinfusion_update(s_preinfusion_shot_id, 2U, true, false));
    assert(forward_composition_frame(COFFEE_DIR_LCC_TO_GICAR, lcc,
        sizeof(lcc), forwarded_lcc, &event));
    assert((forwarded_lcc[2] & 0x30U) == 0x20U);
    s_preinfusion_failure_reason = 1U;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_terminal_status == COFFEE_SHOT_INTERRUPTED);
    assert(!s_input.pump && !s_input.valve);
    assert(forward_composition_frame(COFFEE_DIR_LCC_TO_GICAR, lcc,
        sizeof(lcc), forwarded_lcc, &event));
    assert((forwarded_lcc[2] & 0x30U) == 0);
    make_composition_gicar(false, gicar);
    assert(forward_composition_frame(COFFEE_DIR_GICAR_TO_LCC, gicar,
        sizeof(gicar), forwarded_gicar, &event));
    assert((forwarded_gicar[1] & 0x08U) == 0 && !event.preinfusion_stop);
}

static void configure_output_stop(const char *shot_id, int32_t output_cg,
                                  int32_t flow_cg_s, uint32_t delay_ms) {
    snprintf(s_shot_live.shot_id, sizeof(s_shot_live.shot_id), "%s", shot_id);
    s_input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    s_input.brew_button = 0;
    s_input.brew_button_rx_us = (uint64_t)s_now_us;
    s_shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    s_shot_live.scale_eligible = 1;
    s_shot_live.start_monotonic_us = (uint64_t)s_now_us;
    s_shot_live.has_last_weight_delta = 1;
    s_shot_live.last_weight_delta_cg = output_cg;
    s_stop_input.ready = 1;
    s_stop_input.run_generation = s_stop_input.lifecycle_epoch = 1;
    s_stop_input.telemetry_gap_generation = s_input.telemetry_gap_generation;
    s_stop_input.target_valid = 1;
    s_stop_input.target_output_g = 40.0f;
    s_stop_input.shot_reported_flow_cg_s = flow_cg_s;
    s_stop_input.scale_sample_valid = 1;
    s_stop_input.scale_generation = s_stop_input.scale_sequence = 1;
    s_stop_input.scale_received_us = (uint64_t)s_now_us;
    s_stop_scale.selected = s_stop_scale.connected = s_stop_scale.sample_valid = 1;
    s_stop_scale.sample_generation = s_stop_scale.connection_generation = 1;
    s_stop_scale.sample_sequence = 1;
    s_stop_scale.sample_received_us = (uint64_t)s_now_us;
    coffee_brew_command_t request = {0};
    request.kind = COFFEE_BREW_CMD_OUTPUT_STOP;
    request.stop_enabled = 1;
    request.stop_target_cg = 4000;
    request.stop_run_generation = request.stop_lifecycle_epoch = 1;
    request.stop_scale_generation = request.stop_connection_generation = 1;
    request.stop_delay_ms = delay_ms;
    snprintf(request.stop_shot_id, sizeof(request.stop_shot_id), "%s", shot_id);
    coffee_brew_status_t status;
    assert(coffee_brew_runtime_command(&request, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
}

static void admit_output_stop(int32_t output_cg, int32_t flow_cg_s,
                              uint32_t delay_ms) {
    start_controlled_shot();
    configure_output_stop("output-shot", output_cg, flow_cg_s, delay_ms);
}

static void test_output_stop_runs_in_brew_cycle(void) {
    const uint32_t wakes_before = s_control_owner_wake_calls;
    admit_output_stop(3999, 0, 0);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t status;
    coffee_brew_runtime_status(&status);
    assert(status.output_stop_state == 1 && status.engaged);
    s_shot_live.last_weight_delta_cg = 4000;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.output_stop_state == 2 && status.armed && !status.engaged);
    assert(s_lifecycle_stops == 1 && strcmp(status.reason, "weight_stop") == 0);
    assert(s_control_owner_wake_calls > wakes_before);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_stops == 1);

    admit_output_stop(3950, 100, 500);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.output_stop_state == 2 && status.output_stop_predicted_mcg == 4000000);
    assert(status.output_stop_scale_sequence == 1 && s_lifecycle_stops == 1);
}

static void test_manual_press_wins_with_full_event_batch(void) {
    for (unsigned count = COFFEE_MACHINE_EVENT_BATCH_MAX;
         count <= COFFEE_MACHINE_EVENT_BATCH_MAX + 1; ++count) {
        admit_output_stop(3999, 0, 0);
        s_now_us += 1000;
        refresh_fresh_sample((uint64_t)s_now_us);
        push_gicar_event(false, false, false);
        push_gicar_event(true, false, false);
        for (unsigned i = 2; i < count; ++i) push_lcc_event(true, true);
        s_shot_live.last_weight_delta_cg = 4000;
        if (count > COFFEE_MACHINE_EVENT_BATCH_MAX) {
            s_refuse_next_path_off = true;
            coffee_brew_runtime_host_test_task_once();
            assert(s_input.pump && s_input.valve && s_lifecycle_stops == 0);
        }
        coffee_brew_runtime_host_test_task_once();
        coffee_brew_status_t status;
        coffee_brew_runtime_status(&status);
        assert(strcmp(status.reason, "manual_stop") == 0 && s_lifecycle_stops == 1);
        assert(!s_input.pump && !s_input.valve && s_auto_stop_admissions == 0);
    }
}

static void test_heater_loss_preserves_extraction(void) {
    start_controlled_shot();
    s_now_us += 250000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_refuse_heater_renew = true;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t status;
    coffee_brew_runtime_status(&status);
    assert(status.armed && !status.engaged && status.brew_path_owner_active &&
        s_input.pump && s_input.valve && s_lifecycle_stops == 0);
    s_refuse_heater_renew = false;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.sensor_rx_us -= 600000;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "stale_temperature") == 0 &&
        !status.engaged && s_input.pump && s_input.valve && s_lifecycle_stops == 0);
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged && s_input.pump && s_input.valve);
}

static void test_staged_cycle_prioritizes_whole_shot_yield_and_releases_path(void) {
    admit_output_stop(400, 100, 500);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t status;
    coffee_brew_runtime_status(&status);
    assert(status.output_stop_state == 1 && status.output_stop_output_cg == 400);

    /* Keep the pre-extraction 4 g in the shot total when adding 35.5 g. */
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_stop_input.scale_received_us = s_stop_scale.sample_received_us = (uint64_t)s_now_us;
    s_stop_input.scale_sequence = s_stop_scale.sample_sequence = 2;
    s_shot_live.last_weight_delta_cg += 3550;
    s_staged_finish = true;
    s_refuse_next_path_off = true;
    coffee_brew_runtime_host_test_task_once();
    assert(s_staged_decisions == 0 && s_lifecycle_stops == 0);
    assert(s_input.pump && s_input.valve);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_staged_decisions == 0 && s_lifecycle_stops == 1);
    assert(strcmp(status.reason, "weight_stop") == 0);
    assert(strcmp(s_lifecycle_reason, "weight_stop") == 0);
    assert(status.output_stop_state == 2 && !s_input.pump && !s_input.valve);
    assert(status.output_stop_output_cg == 3950 && status.output_stop_predicted_mcg == 4000000);

    admit_output_stop(3999, 0, 0);
    s_staged_finish = true;
    s_refuse_next_path_off = true;
    coffee_brew_runtime_host_test_task_once();
    assert(s_input.pump && s_input.valve && s_lifecycle_stops == 0);
    s_staged_finish = false;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_staged_decisions == 1 && s_lifecycle_stops == 1);
    assert(strcmp(status.reason, "profile_finish") == 0);
    assert(strcmp(s_lifecycle_reason, "profile_finish") == 0);
    assert(s_lifecycle_terminal_status == COFFEE_SHOT_COMPLETE);
    assert(s_lifecycle_thermal_close_reason == COFFEE_SHOT_THERMAL_CLOSE_NONE);
    assert(!s_input.pump && !s_input.valve);
}

static void test_output_stop_recovers_observations_and_refused_off(void) {
    for (unsigned fault = 0; fault < 7; ++fault) {
        admit_output_stop(3999, 0, 0);
        s_shot_live.last_weight_delta_cg = 4000;
        switch (fault) {
            case 0: s_input.brew_button = 1; break;
            case 1: s_stop_scale.address[0]++; break;
            case 2: s_stop_input.scale_generation++; break;
            case 3: s_stop_input.telemetry_gap_generation++; break;
            case 4: s_input.timer_state = COFFEE_MACHINE_TIMER_CLEANING; break;
            case 5: s_stop_scale.sample_received_us -= 500001; break;
            case 6: s_stop_input.lifecycle_epoch++; break;
        }
        coffee_brew_runtime_host_test_task_once();
        coffee_brew_status_t status;
        coffee_brew_runtime_status(&status);
        if (fault == 3) {
            assert(status.output_stop_state == 2 && !s_input.pump && !s_input.valve);
            continue;
        }
        assert(status.armed && s_auto_stop_admissions == 0);
        if (fault == 1 || fault == 4 || fault == 6) {
            assert(status.output_stop_state == 4);
            continue;
        }
        assert(status.output_stop_state == 1);
        s_input.brew_button = 0;
        s_stop_input.scale_generation = s_stop_scale.sample_generation;
        s_stop_scale.sample_received_us = (uint64_t)s_now_us;
        coffee_brew_runtime_host_test_task_once();
        assert(s_auto_stop_admissions == 1 && !s_input.pump && !s_input.valve);
    }
    admit_output_stop(3999, 0, 0);
    s_refuse_next_auto_stop = true;
    s_shot_live.last_weight_delta_cg = 4000;
    coffee_brew_runtime_host_test_task_once();
    assert(s_input.pump && s_input.valve && s_auto_stop_admissions == 0);
    s_shot_live.last_weight_delta_cg = 3999;
    s_refuse_next_path_off = true;
    coffee_brew_runtime_host_test_task_once();
    assert(s_input.pump && s_input.valve && s_lifecycle_stops == 0);
    coffee_brew_runtime_host_test_task_once();
    assert(!s_input.pump && !s_input.valve && s_lifecycle_stops == 1);
    admit_output_stop(3999, 0, 0);
    s_shot_live.last_weight_delta_cg = 4000;
    coffee_brew_command_t disabled = {0};
    disabled.kind = COFFEE_BREW_CMD_OUTPUT_STOP;
    coffee_brew_status_t status;
    assert(coffee_brew_runtime_command(&disabled, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_stops == 0);

    admit_output_stop(3999, 0, 0);
    s_stop_input.lifecycle_epoch++;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.output_stop_state == 4 && status.armed && status.engaged);
    /* End the invalidated shot, then admit another under the same arm/session. */
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    submit_native_brew_request();
    acknowledge_native_path_start();
    configure_output_stop("next-output-shot", 4000, 0, 0);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.output_stop_state == 2 && status.armed && !status.engaged &&
           s_auto_stop_admissions == 1);
}

static void test_weight_stop_routes_directly_to_native_owner(void) {
    start_controlled_shot();
    snprintf(s_shot_live.shot_id, sizeof(s_shot_live.shot_id), "weight-shot");
    s_shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    const uint32_t programs_before = s_program_calls;
    coffee_brew_command_t request = {0};
    request.kind = COFFEE_BREW_CMD_WEIGHT_STOP;
    request.owner_id = COFFEE_BREW_OWNER_ID;
    request.stop_run_generation = 1;
    request.stop_lifecycle_epoch = 1;
    snprintf(request.stop_shot_id, sizeof(request.stop_shot_id), "weight-shot");
    memcpy(request.session_id, TEST_SESSION, sizeof(TEST_SESSION));
    request.config = config();
    coffee_brew_status_t status = {0};
    coffee_brew_command_result_t result =
        coffee_brew_runtime_command(&request, 100, &status);
    if (result != COFFEE_BREW_RESULT_OK)
        fprintf(stderr, "weight stop result=%d command=%d reason=%s active=%u recorder=%u shot=%s run=%u life=%u\n",
            result, status.command_result, status.reason, status.engaged,
            s_lifecycle_starts != 0,
            s_shot_live.shot_id, 1U, 1U);
    assert(result == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_status(&status);
    assert(status.armed == 1 && status.engaged == 0);
    assert(s_input.pump == 0 && s_input.valve == 0 &&
           s_program_calls == programs_before &&
           s_lifecycle_stops == 1);
    assert(s_lifecycle_terminal_status == COFFEE_SHOT_COMPLETE);
}

static void test_reset_does_not_rearm_active_native_path(void) {
    start_controlled_shot();
    coffee_brew_status_t status = {0};
    const uint32_t path_programs = s_path_program_calls;
    const uint32_t releases = s_release_calls;
    s_temperature_learning_snapshot.reset_epoch = 2;
    s_temperature_learning_snapshot.reset_pending = 1;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 1 && s_input.pump && s_input.valve &&
           s_path_program_calls == path_programs && s_release_calls == releases);

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 0 && !s_input.pump && !s_input.valve &&
           s_release_calls == releases + 1U);
}

static void test_cycle_metrics_include_bridge_waits_not_plugin_only(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us - 1000U, 2);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_lcc_event(true, true);
    s_bridge_delay_us = 2500;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);

    assert(s_claim_calls == 1 && s_program_calls == 1);
    assert(s_plugin_step_calls == 1);
    assert(status.last_step_us == 0);
    assert(status.last_bridge_us >= 5000);
    assert(status.last_cycle_us >= status.last_bridge_us);
    assert(status.max_bridge_us >= status.last_bridge_us);
    assert(status.max_cycle_us >= status.last_cycle_us);
}

static void test_repeated_fresh_sample_renews_owner_without_plugin_step(void) {
    start_controlled_shot();
    uint32_t steps = s_plugin_step_calls;
    uint32_t programs = s_program_calls;
    uint32_t renewals = s_owner_renew_calls;
    const uint64_t last_sample_rx_us = s_input.sensor_rx_us;
    assert(s_last_program_origin_us == (uint64_t)s_now_us);
    assert(s_last_program_period_us == 1000000U);
    assert(s_last_program_on_us == 1000000U);

    /* The cached sensor remains fresh, but no new PID sample arrives. */
    s_now_us += 200000;
    coffee_brew_runtime_host_test_task_once();

    assert(s_plugin_step_calls == steps);
    assert(s_program_calls == programs);
    assert(s_owner_renew_calls == renewals + 1U);

    /* An out-of-order but still fresh sample is ignored until a newer sample
     * arrives; it cannot cancel the shot or rewind the PID timestamp. */
    s_now_us += 100000U;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.sensor_rx_us = last_sample_rx_us - 1000U;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t status = {0};
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && status.armed && status.engaged &&
           s_lifecycle_stops == 0U && s_lifecycle_cancels == 0U);

    s_now_us += 100000U;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 1U && status.armed && status.engaged &&
           s_lifecycle_stops == 0U && s_lifecycle_cancels == 0U);
}

static void test_duty_updates_keep_window_origin_and_cover_extremes(void) {
    start_controlled_shot();
    /* Isolate physical duty rounding from the model's water-load feedforward. */
    s_native_request_snapshot.target_temperature_c = 22.0f;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    const uint64_t origin = s_last_program_origin_us;
    const uint32_t programs = s_program_calls;
    const uint32_t steps = s_plugin_step_calls;
    coffee_brew_status_t status = {0};

    s_override_plugin_demand = true;
    s_plugin_demand = 0.25f;
    s_now_us += 250000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    assert(s_program_calls == programs + 1U);
    assert(s_last_program_origin_us == origin);
    assert(s_last_program_on_us == 288938U);
    assert(s_plugin_step_calls == steps + 1U);

    /* No new sample means the executor keeps its last duty; PID is not rerun. */
    s_now_us += 100000;
    coffee_brew_runtime_host_test_task_once();
    assert(s_program_calls == programs + 1U &&
           s_plugin_step_calls == steps + 1U);

    s_plugin_demand = 0.0f;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    assert(s_program_calls == programs + 2U &&
           s_last_program_on_us == 38938U);
    assert(s_last_program_origin_us == origin);

    s_plugin_demand = 1.0f;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    assert(s_program_calls == programs + 3U &&
           s_last_program_on_us == 1000000U);
    assert(s_last_program_origin_us == origin);

    s_plugin_demand = 0.000001f;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    assert(s_program_calls == programs + 4U &&
           s_last_program_on_us == 38939U);
    assert(s_last_program_origin_us == origin);
    assert(s_plugin_step_calls == steps + 4U);
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 1 && s_release_calls == 0);
}

static void test_ring_retention_counter_does_not_block_active_control(void) {
    start_controlled_shot();
    coffee_brew_status_t status = {0};
    for (unsigned i = 0; i < 40; ++i) {
        s_now_us += 100000;
        fill_input((uint64_t)s_now_us, 3);
        s_input.brew_button = 0;
        s_input.pump = 1;
        s_input.valve = 1;
        push_gicar_event(false, false, false);
        push_lcc_event(true, true);
        coffee_brew_runtime_host_test_task_once();
        coffee_brew_runtime_status(&status);
        assert(status.engaged == 1);
        assert(strcmp(status.reason, "controlling") == 0);
        assert(s_plugin_step_calls == i + 2U);
    }
    assert(s_machine_event_ring.lost > 0);
    assert(status.machine_event_lost == s_machine_event_ring.lost);
}

static void test_active_press_during_ring_gap(void) {
    start_controlled_shot();
    coffee_brew_status_t status = {0};
    uint32_t steps = s_plugin_step_calls;
    for (unsigned i = 0; i < COFFEE_MACHINE_EVENT_CAPACITY + 1U; ++i)
        push_gicar_event(true, false, false);
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 3);
    s_input.brew_button = 1;
    s_input.brew_button_rx_us = (uint64_t)s_now_us;
    s_input.pump = 1;
    s_input.valve = 1;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && status.engaged == 0);
    assert(strcmp(status.reason, "manual_stop") == 0 && !s_input.pump && !s_input.valve);

    start_controlled_shot();
    steps = s_plugin_step_calls;
    push_gap_event(1);
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 3);
    s_input.brew_button = 1;
    s_input.brew_button_rx_us = (uint64_t)s_now_us;
    s_input.pump = 1;
    s_input.valve = 1;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && status.engaged == 0);
    assert(strcmp(status.reason, "manual_stop") == 0 && !s_input.pump && !s_input.valve);
}

static void test_saturated_event_sequence_reports_failed_pushes(void) {
    start_controlled_shot();
    coffee_brew_status_t status = {0};
    uint32_t steps = s_plugin_step_calls;
    s_machine_event_ring.sequence = UINT32_MAX;
    coffee_machine_event_t failed_event = {0};
    failed_event.kind = COFFEE_MACHINE_EVENT_FRAME;
    failed_event.direction = COFFEE_DIR_GICAR_TO_LCC;
    assert(!coffee_machine_event_ring_push(&s_machine_event_ring,
                                           &failed_event));
    assert(s_machine_event_ring.lost != 0);
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 3);
    s_input.brew_button = 1;
    s_input.pump = 1;
    s_input.valve = 1;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && status.engaged == 0);
    assert(strcmp(status.reason, "telemetry_gap") == 0);
}

static void test_lcc_timer_does_not_end_native_shot(void) {
    coffee_brew_status_t status = {0};
    uint32_t steps;
    start_controlled_shot();
    steps = s_plugin_step_calls;
    uint32_t resets = s_plugin_reset_calls;
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 3);
    s_input.brew_button = 0;
    s_input.pump = 1;
    s_input.valve = 1;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 1U);
    assert(s_plugin_reset_calls == resets);
    assert(status.engaged == 1 && s_claim_calls == 1 && s_release_calls == 0);
    assert(strcmp(status.reason, "controlling") == 0);

    steps = s_plugin_step_calls;
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 4);
    s_input.brew_button = 0;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 1U && status.engaged == 1);
    assert(s_plugin_reset_calls == resets && s_release_calls == 0);

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 0 && s_release_calls == 1 &&
           strcmp(status.reason, "manual_stop") == 0);
}

static void test_transient_steam_and_hot_water_events_block_control(void) {
    coffee_brew_status_t status = {0};
    uint32_t steps;

    start_controlled_shot();
    steps = s_plugin_step_calls;
    push_gicar_event(true, true, false);
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && status.engaged == 0);
    assert(strcmp(status.reason, "steam_button_event") == 0);
    assert(status.armed && !status.brew_path_owner_active &&
           !status.brew_path_pump_on && !status.brew_path_valve_on &&
           s_lifecycle_thermal_close_reason ==
               COFFEE_SHOT_THERMAL_CLOSE_STEAM);

    start_controlled_shot();
    steps = s_plugin_step_calls;
    push_gicar_event(true, false, true);
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && status.engaged == 0);
    assert(strcmp(status.reason, "hot_water_button_event") == 0);
    assert(status.armed && !status.brew_path_owner_active &&
           !status.brew_path_pump_on && !status.brew_path_valve_on &&
           s_lifecycle_thermal_close_reason ==
               COFFEE_SHOT_THERMAL_CLOSE_WATER);
}

static void configure_steam_override(void) {
    coffee_brew_command_t request = {0};
    request.kind = COFFEE_BREW_CMD_STEAM_CONFIGURE;
    request.config = config();
    request.config.target_temperature_c = 140.0f;
    request.config.e_c = 0.0f;
    request.config.ki = 0.0f;
    request.config.kd = 0.0f;
    request.brew_enabled = 0;
    request.steam_enabled = 1;
    coffee_brew_status_t status = {0};
    assert(coffee_brew_runtime_command(&request, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
    assert(status.command_result == 0);
    assert(status.steam_override_enabled == 1);
    assert(fabsf(status.steam_target_temperature_c - 140.0f) < 0.001f);
}

static void start_steam_override(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.steam_mode = 1;
    s_input.hot_water_button = 1;
    s_input.hot_water_button_rx_us = (uint64_t)s_now_us;
    s_input.sensor_temperature_c = 139.0f;
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    configure_steam_override();
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    push_gicar_event(false, false, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 1 && status.control_mode == 2);
    assert(s_plugin_step_calls == 0 && s_claim_calls == 1);
    assert(fabsf(status.steam_pid_demand - 0.2f) < 0.001f &&
           fabsf(status.total_demand - 0.2f) < 0.001f &&
           status.feedforward_demand == 0.0f);
}

static void test_steam_pid_uses_raw_target_and_survives_held_water(void) {
    start_steam_override();
    coffee_brew_status_t status = {0};
    for (unsigned i = 0; i < 21; ++i) {
        s_now_us += 100000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.steam_mode = 1;
        s_input.timer_known = 1;
        s_input.timer_state = COFFEE_MACHINE_TIMER_READY;
        s_input.hot_water_button = 1;
        s_input.hot_water_button_rx_us = (uint64_t)s_now_us;
        s_input.sensor_temperature_c = 139.0f;
        push_gicar_event(false, false, true);
        coffee_brew_runtime_host_test_task_once();
        coffee_brew_runtime_status(&status);
        assert(status.engaged == 1 && status.control_mode == 2);
    }
    assert(s_now_us > 3000000);
    assert(s_plugin_step_calls == 0 && s_release_calls == 0);
    assert(fabsf(status.steam_target_temperature_c - 140.0f) < 0.001f);

    const uint32_t releases_before = s_release_calls;
    s_now_us += 600000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.hot_water_button = 1;
    s_input.hot_water_button_rx_us = (uint64_t)s_now_us;
    push_gicar_event(false, false, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.armed && status.engaged && status.control_mode == 2 &&
           s_plugin_step_calls == 0 && s_release_calls == releases_before);
}

static void test_steam_pid_releases_on_stale_input_and_mode_exit(void) {
    coffee_brew_status_t status = {0};
    start_steam_override();
    s_now_us += 600000;
    /* Native now advances while the last Gicar/LCC/sensor sample goes stale. */
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 0 && s_release_calls == 1);

    start_steam_override();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.steam_mode = 0;
    s_input.hot_water_button = 0;
    push_gicar_event(false, true, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged == 0 && s_release_calls == 1);
}

static void configure_preheat_override_gains(bool enabled, float kp,
        float ki, float kd) {
    coffee_brew_command_t request = {0};
    request.kind = COFFEE_BREW_CMD_PREHEAT_CONFIGURE;
    request.config = config();
    request.config.kp = kp;
    request.config.ki = ki;
    request.config.kd = kd;
    request.preheat_enabled = enabled ? 1U : 0U;
    coffee_brew_status_t status = {0};
    assert(coffee_brew_runtime_command(&request, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
    assert(status.command_result == 0);
    assert(status.preheat_override_enabled == (enabled ? 1U : 0U));
}

static void configure_preheat_override(bool enabled) {
    configure_preheat_override_gains(enabled, 0.2f, 0.0f, 0.0f);
}

static void configure_preheat_default_gains(bool enabled) {
    configure_preheat_override_gains(enabled, 0.022f, 0.000075f, 0.0f);
}

static void start_preheat_override(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.sensor_temperature_c = 105.0f;
    s_selected_recipe_valid = 1U;
    s_selected_recipe_target_temperature_c = 97.0f;
    coffee_brew_status_t status = {0};
    coffee_brew_command_t replace = {0};
    replace.kind = COFFEE_BREW_CMD_REPLACE;
    replace.owner_id = COFFEE_BREW_OWNER_ID;
    memcpy(replace.session_id, TEST_SESSION, sizeof(TEST_SESSION));
    replace.config = config();
    replace.config.e_c = 10.0f;
    assert(coffee_brew_runtime_command(&replace, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
    configure_preheat_override(true);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.armed && status.engaged && status.control_mode == 3U);
    assert(status.preheat_override_enabled == 1U);
    assert(fabsf(status.preheat_target_temperature_c - 106.0f) < 0.001f);
    assert(fabsf(status.preheat_pid_demand - 0.2f) < 0.001f);
    assert(s_plugin_step_calls == 0U && s_claim_calls == 1U);
}

static void start_cold_preheat_override(void) {
    s_now_us = 30000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_WARMING);
    s_input.sensor_temperature_c = 20.0f;
    s_input.heater_actual_valid = 0U;
    s_selected_recipe_valid = 1U;
    s_selected_recipe_target_temperature_c = 94.0f;
    coffee_brew_status_t status = {0};
    coffee_brew_command_t replace = {0};
    replace.kind = COFFEE_BREW_CMD_REPLACE;
    replace.owner_id = COFFEE_BREW_OWNER_ID;
    memcpy(replace.session_id, TEST_SESSION, sizeof(TEST_SESSION));
    replace.config = config();
    replace.config.e_c = 10.0f;
    assert(coffee_brew_runtime_command(&replace, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
    configure_preheat_default_gains(true);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.control_mode == 3U &&
           status.preheat_target_temperature_c == 130.0f &&
           strcmp(status.reason, "preheat_warmup_heating") == 0 &&
           status.preheat_pid_demand == 0.0f);
}

static void test_preheat_uses_selected_recipe_target_minus_one_with_e(void) {
    coffee_brew_status_t status = {0};
    start_preheat_override();

    const uint32_t releases = s_release_calls;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1U;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.armed && status.engaged && status.control_mode == 3U);
    assert(s_release_calls == releases && s_lifecycle_requests == 0U);
    assert(s_plugin_step_calls == 0U);
}

static void test_preheat_cold_epoch_waits_for_history_then_uses_learned_model(void) {
    s_now_us = 30000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_WARMING);
    s_input.sensor_temperature_c = 20.0f;
    s_input.heater_actual_valid = 0U;
    s_machine_powered_at_us = (uint64_t)s_now_us + 100000ULL;
    s_selected_recipe_valid = 1U;
    s_selected_recipe_target_temperature_c = 94.0f;
    s_temperature_learning_snapshot.thermal_model_available = 1U;
    s_temperature_learning_snapshot.heater_gain_micro_c_s = 617397U;
    s_temperature_learning_snapshot.heater_delay_ms = 22000U;
    s_machine_powered_at_us = (uint64_t)s_now_us + 100000ULL;
    /* The cold sample arrives before powered_at_us and before calibration. */
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t status = {0};
    coffee_brew_command_t replace = {0};
    replace.kind = COFFEE_BREW_CMD_REPLACE;
    replace.owner_id = COFFEE_BREW_OWNER_ID;
    memcpy(replace.session_id, TEST_SESSION, sizeof(TEST_SESSION));
    replace.config = config();
    replace.config.e_c = 10.0f;
    assert(coffee_brew_runtime_command(&replace, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
    configure_preheat_default_gains(true);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(!status.engaged && s_claim_calls == 0U &&
           strcmp(status.reason, "preheat_waiting_power_epoch_sample") == 0);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.sensor_temperature_c = 20.0f;
    s_input.heater_actual_valid = 0U;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.control_mode == 3U &&
           status.preheat_target_temperature_c == 130.0f &&
           status.preheat_pid_demand == 0.0f &&
           strcmp(status.reason, "preheat_warmup_heating") == 0);
    assert(status.active_model_source == 2U &&
           status.active_heater_gain_micro_c_s == 617397U &&
           status.active_heater_delay_ms == 22000U);
    assert(s_last_program_on_us == 0U);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_seed_preheat_history(20.0f, 0.0f, 0.0f);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.control_mode == 3U &&
           strcmp(status.reason, "preheat_warmup_heating") == 0 &&
           fabsf(status.preheat_pid_demand - 1.0f) < 0.001f &&
           s_last_program_on_us == 1000000U);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.sensor_temperature_c = 108.0f;
    coffee_brew_runtime_host_test_seed_preheat_history(108.0f, 1.0f, 1.0f);
    float predicted_peak_c = 0.0f;
    assert(coffee_brew_runtime_host_test_current_coast_peak(&predicted_peak_c));
    assert(predicted_peak_c >= 130.4f && predicted_peak_c <= 130.7f);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.control_mode == 3U &&
           strcmp(status.reason, "preheat_warmup_coasting") == 0 &&
           status.preheat_pid_demand == 0.0f && s_last_program_on_us == 0U);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.sensor_temperature_c = 107.0f;
    coffee_brew_runtime_host_test_seed_preheat_history(107.0f, 1.0f, 1.0f);
    assert(coffee_brew_runtime_host_test_current_coast_peak(&predicted_peak_c));
    assert(predicted_peak_c >= 129.4f && predicted_peak_c < 130.0f);
    configure_preheat_default_gains(true); /* A gain edit does not restart boost. */
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "preheat_warmup_coasting") == 0 &&
           status.preheat_pid_demand == 0.0f && s_last_program_on_us == 0U);

    /* Follow a cooling tail instead of jumping several degrees in one sample.
     * The hold PID must take over while still above the hold target. */
    for (unsigned i = 0; i < 2000; ++i) {
        s_now_us += 100000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.sensor_temperature_c = 107.0f - i * 0.004f;
        coffee_brew_runtime_host_test_seed_preheat_history(
            s_input.sensor_temperature_c, 0.0f, 0.0f);
        coffee_brew_runtime_host_test_task_once();
        coffee_brew_runtime_status(&status);
        if (strcmp(status.reason, "preheat_controlling") == 0) break;
    }
    assert(status.control_mode == 3U &&
           fabsf(status.preheat_target_temperature_c - 103.0f) < 0.001f &&
           strcmp(status.reason, "preheat_controlling") == 0 &&
           s_input.sensor_temperature_c > 103.0f &&
           status.preheat_pid_demand > 0.0f &&
           status.preheat_pid_demand < 0.1f);

    /* A new cold telemetry epoch can qualify after the prior epoch reached hold. */
    s_machine_powered_at_us = (uint64_t)s_now_us + 100000ULL;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_machine_powered_at_us = (uint64_t)s_now_us;
    s_input.sensor_temperature_c = 20.0f;
    coffee_brew_runtime_host_test_seed_preheat_history(20.0f, 0.0f, 0.0f);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "preheat_warmup_heating") == 0 &&
           fabsf(status.preheat_target_temperature_c - 130.0f) < 0.001f);

}

static void test_preheat_cooling_handoff_closes_the_thermal_loop(void) {
    /* Exercise production control against a delayed first-order heater. The
     * second plant loses twice the nominal model heat, so the handoff has to
     * use the observed cooling slope, not just assume nominal idle loss. Repeat
     * with sensor-sized steps to catch a noisy heat-loss estimate at handoff.
     * Before this fix the minima were 91.21/89.33 displayed, followed by
     * 369/526 seconds outside +/-0.5 C after entering hold. */
    const float losses[] = {0.0389380531f, 0.08f, 0.0389380531f, 0.08f};
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        start_cold_preheat_override();
        float temperature = 130.0f, heater_lag = 0.0f;
        float heater_history[220] = {0};
        float minimum = 150.0f, maximum_after_target = 0.0f;
        float handoff_s = -1.0f, last_outside_band_s = -1.0f;
        bool crossed_target = false;

        /* Enter the actual coast state after boost; model and plant start
         * after the boost's queued heat has dissipated. */
        s_now_us += 100000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.sensor_temperature_c = temperature;
        coffee_brew_runtime_host_test_seed_preheat_history(temperature, 0, 0);
        coffee_brew_runtime_host_test_task_once();
        for (unsigned i = 0; i < 24000; ++i) {
            const float delayed_heater = heater_history[i % 220];
            heater_history[i % 220] =
                (float)s_last_program_on_us / 1000000.0f;
            heater_lag += (1.0f - expf(-0.1f / 18.4408f)) *
                (delayed_heater - heater_lag);
            temperature += 0.617397f *
                (heater_lag - losses[scenario]) * 0.1f;
            s_now_us += 100000;
            refresh_fresh_sample((uint64_t)s_now_us);
            s_input.sensor_temperature_c = scenario < 2 ? temperature :
                roundf(temperature / 0.0816f) * 0.0816f;
            s_input.heater_actual_permille = (uint16_t)lrintf(
                (float)s_last_program_on_us / 1000.0f);
            coffee_brew_runtime_host_test_task_once();
            coffee_brew_status_t status = {0};
            coffee_brew_runtime_status(&status);
            assert(status.control_mode == 3U && status.armed);
            if (strcmp(status.reason, "preheat_controlling") != 0) {
                assert(handoff_s < 0.0f && s_last_program_on_us == 0U);
                continue;
            }
            if (handoff_s < 0.0f) {
                handoff_s = i * 0.1f;
                assert(temperature > 103.0f);
            }
            if (i * 0.1f - handoff_s < 40.4f) {
                /* Supply the observed heat loss while the heater responds. */
                assert(fabsf((float)s_last_program_on_us / 1000000.0f -
                             losses[scenario]) < 0.01f);
            }
            if (temperature < minimum) minimum = temperature;
            if (temperature <= 103.0f) crossed_target = true;
            if (crossed_target && temperature > maximum_after_target)
                maximum_after_target = temperature;
            if (fabsf(temperature - 103.0f) > 0.5f)
                last_outside_band_s = i * 0.1f;
        }
        assert(handoff_s > 0.0f && crossed_target);
        assert(minimum >= 102.35f && maximum_after_target <= 103.5f);
        assert(last_outside_band_s - handoff_s < 150.0f);
    }
}

static void test_preheat_coast_forecast_includes_queue_and_lag_tail(void) {
    float queued_delay_end = 0.0f;
    float queued_peak = 0.0f;
    float empty_delay_end = 0.0f;
    float empty_peak = 0.0f;
    assert(coffee_brew_runtime_host_test_coast_peak(1.0f, 0.0f,
        &queued_delay_end, &queued_peak));
    assert(coffee_brew_runtime_host_test_coast_peak(0.0f, 0.0f,
        &empty_delay_end, &empty_peak));
    assert(queued_delay_end > empty_delay_end + 0.1f);
    assert(queued_peak > queued_delay_end + 0.1f);
    assert(queued_peak > empty_peak + 0.5f);
    /* The runtime stage witness above holds heater output at zero while
     * telemetry cannot provide a complete valid delay history. */
    assert(queued_peak < 102.0f);
}

static void test_preheat_is_disabled_by_default_and_releases_unsafe_input(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.armed && !status.engaged && status.control_mode == 0U);
    assert(status.preheat_override_enabled == 0U && s_claim_calls == 0U);
    assert(strcmp(status.reason, "waiting_for_start") == 0);

    start_preheat_override();
    const uint32_t releases = s_release_calls;
    s_now_us += 600000;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.armed && !status.engaged && status.control_mode == 0U);
    assert(strcmp(status.reason, "stale_gicar") == 0);
    assert(s_release_calls == releases + 1U && s_plugin_step_calls == 0U);
}

static void test_preheat_hands_off_to_brew_on_release(void) {
    coffee_brew_status_t status = {0};
    start_cold_preheat_override();

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1U;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged && status.control_mode == 3U &&
           s_lifecycle_requests == 0U);

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_input.sensor_temperature_c = 110.0f;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    assert(s_lifecycle_admissions == 1U && s_path_program_calls == 1U);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.pump = 1U;
    s_input.valve = 1U;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.armed && status.engaged && status.control_mode == 1U);
    assert(s_plugin_step_calls != 0U && status.preheat_pid_demand == 0.0f);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    s_input.brew_button = 1U;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(!status.engaged && status.control_mode == 0U);
    assert(strcmp(status.reason, "manual_stop") == 0);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_LAST_SHOT;
    s_input.brew_button = 0U;
    s_input.brew_rise_rx_us = 0U;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged && status.control_mode == 3U);
    assert(fabsf(status.preheat_target_temperature_c - 103.0f) < 0.001f &&
           strcmp(status.reason, "preheat_controlling") == 0);
}

static void test_cold_preheat_rearm_consumes_started_epoch_boost(void) {
    coffee_brew_status_t status = {0};
    start_cold_preheat_override();
    assert(command(COFFEE_BREW_CMD_DISARM, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.control_mode == 3U &&
           fabsf(status.preheat_target_temperature_c - 103.0f) < 0.001f &&
           strcmp(status.reason, "preheat_controlling") == 0);
}

static void test_preheat_disable_steam_and_cleaning_transitions(void) {
    coffee_brew_status_t status = {0};
    start_cold_preheat_override();
    const uint32_t releases = s_release_calls;
    configure_preheat_override(false);
    coffee_brew_runtime_status(&status);
    assert(!status.preheat_override_enabled && !status.engaged &&
           status.control_mode == 0U && s_release_calls == releases + 1U);

    configure_preheat_default_gains(true);
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.control_mode == 3U &&
           fabsf(status.preheat_target_temperature_c - 103.0f) < 0.001f &&
           strcmp(status.reason, "preheat_controlling") == 0);

    start_cold_preheat_override();
    configure_steam_override();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.steam_mode = 1U;
    s_input.sensor_temperature_c = 139.0f;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged && status.control_mode == 2U);
    assert(status.preheat_override_enabled && status.preheat_pid_demand == 0.0f);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.steam_mode = 0U;
    s_input.timer_state = COFFEE_MACHINE_TIMER_LAST_SHOT;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.control_mode == 3U &&
           fabsf(status.preheat_target_temperature_c - 103.0f) < 0.001f &&
           strcmp(status.reason, "preheat_controlling") == 0);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(!status.engaged && status.control_mode == 0U);
    assert(status.preheat_override_enabled);
    assert(strcmp(status.reason, "cleaning_cycle") == 0);
}

static void test_preheat_timer_scope_recipe_change_and_off_resume(void) {
    static const uint8_t allowed_states[] = {
        COFFEE_MACHINE_TIMER_WARMING,
        COFFEE_MACHINE_TIMER_COOLING,
        COFFEE_MACHINE_TIMER_READY,
        COFFEE_MACHINE_TIMER_LAST_SHOT,
    };
    coffee_brew_status_t status = {0};
    start_preheat_override();
    for (size_t index = 0; index < sizeof(allowed_states); ++index) {
        s_now_us += 100000;
        refresh_fresh_sample((uint64_t)s_now_us);
        s_input.timer_state = allowed_states[index];
        s_input.sensor_temperature_c = 105.0f;
        push_gicar_event(false, false, false);
        coffee_brew_runtime_host_test_task_once();
        coffee_brew_runtime_status(&status);
        assert(status.engaged && status.control_mode == 3U);
    }

    s_selected_recipe_target_temperature_c = 98.0f;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_READY;
    s_input.sensor_temperature_c = 105.0f;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(fabsf(status.preheat_target_temperature_c - 107.0f) < 0.001f);
    assert(fabsf(status.preheat_pid_demand - 0.4f) < 0.001f);

    const uint32_t releases = s_release_calls;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_OFF;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(!status.engaged && status.control_mode == 0U);
    assert(status.preheat_override_enabled && s_release_calls == releases + 1U);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_WARMING;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged && status.control_mode == 3U);
}

static void test_preheat_releases_for_hot_water_and_resumes_after_exit(void) {
    coffee_brew_status_t status = {0};
    start_cold_preheat_override();
    const uint32_t releases = s_release_calls;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_READY;
    s_input.hot_water_button = 1U;
    s_input.hot_water_button_rx_us = (uint64_t)s_now_us;
    push_gicar_event(false, false, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(!status.engaged && status.control_mode == 0U);
    assert(strcmp(status.reason, "hot_water_button_event") == 0);
    assert(s_release_calls == releases + 1U);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.timer_state = COFFEE_MACHINE_TIMER_READY;
    s_input.hot_water_button = 0U;
    s_input.hot_water_button_rx_us = (uint64_t)s_now_us;
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.engaged && status.control_mode == 3U);
    assert(fabsf(status.preheat_target_temperature_c - 103.0f) < 0.001f &&
           strcmp(status.reason, "preheat_controlling") == 0);
}

static void test_cleaning_releases_override_and_rearms_following_shot(void) {
    start_controlled_shot();
    coffee_brew_status_t status = {0};
    const uint32_t steps = s_plugin_step_calls;
    const uint32_t resets = s_plugin_reset_calls;

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_CLEANING);
    s_input.brew_button = 0;
    push_gicar_event(true, false, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && s_plugin_reset_calls > resets);
    assert(status.engaged == 0 && s_claim_calls == 1 && s_release_calls == 1);
    assert(s_cleaning_handoff_calls == 1);
    assert(strcmp(status.reason, "cleaning_cycle") == 0);

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_CLEANING);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps && status.engaged == 0 &&
           s_claim_calls == 1 && s_release_calls == 1);

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 2);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_lcc_event(true, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 1U && s_claim_calls == 2 &&
           s_release_calls == 1 && status.engaged == 1);
}

static void test_original_path_edge_does_not_change_native_thermal_plan(void) {
    start_controlled_shot();
    coffee_brew_status_t status = {0};
    uint32_t steps = s_plugin_step_calls;
    uint32_t resets = s_plugin_reset_calls;

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 3);
    s_input.brew_button = 1;
    s_input.pump = 0;
    s_input.valve = 1;
    push_lcc_event(false, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 1U);
    assert(s_plugin_reset_calls == resets);
    assert(s_last_plugin_extraction_active == 0);
    assert(status.engaged == 1 && s_claim_calls == 1 && s_release_calls == 0);
    assert(status.pid_demand == 0.5f);
    const float expected_model_feedforward = 4.18f * (94.0f - 22.0f) * 1.3f /
        (998.2186313f * 0.8474f);
    assert(fabsf(status.feedforward_demand - expected_model_feedforward) <
           0.001f);
    assert(status.total_demand == 1.0f);
    assert(status.estimated_flow_ml_s == 0.0f);

    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 3);
    s_input.brew_button = 1;
    s_input.pump = 1;
    s_input.valve = 1;
    push_lcc_event(true, true);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 2U);
    assert(s_plugin_reset_calls == resets);
    assert(s_last_plugin_extraction_active == 1);
    assert(status.engaged == 1 && s_claim_calls == 1 && s_release_calls == 0);
    assert(fabsf(status.feedforward_demand - expected_model_feedforward) <
           0.001f);
    assert(status.estimated_flow_ml_s == 1.0f);
}

static void test_original_lcc_event_does_not_override_output_path_snapshot(void) {
    start_controlled_shot();
    coffee_brew_status_t status = {0};
    uint32_t steps = s_plugin_step_calls;
    uint32_t resets = s_plugin_reset_calls;
    s_now_us += 100000;
    fill_input((uint64_t)s_now_us, 3);
    s_input.brew_button = 1;
    s_input.pump = 1;
    s_input.valve = 1;
    /* The original LCC record says off; current output snapshot remains active. */
    push_lcc_event(false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_plugin_step_calls == steps + 1U);
    assert(s_plugin_reset_calls == resets);
    assert(s_last_plugin_extraction_active == 1);
    assert(status.engaged == 1 && s_claim_calls == 1 && s_release_calls == 0);
    assert(fabsf(status.feedforward_demand -
        4.18f * (94.0f - 22.0f) * 1.3f /
            (998.2186313f * 0.8474f)) < 0.001f);
    assert(status.estimated_flow_ml_s == 1.0f);
}

static void test_module_source_is_explicit_and_not_retained(void) {
    setup_runtime(false);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(status.loaded == 1 && status.armed == 0);
    assert(strcmp(s_module_path, "controller/brew/algorithm.so") == 0);
    coffee_brew_command_t custom = {0};
    custom.kind = COFFEE_BREW_CMD_REPLACE;
    custom.module_from_sd = 1;
    custom.config = config();
    assert(coffee_brew_runtime_command(&custom, 100, &status) == COFFEE_BREW_RESULT_OK);
    assert(status.loaded == 1 && status.armed == 0);
    assert(strcmp(s_module_path, "/sd/modules/brew/algorithm.so") == 0);
    /* An ordinary reload and a newly initialized runtime both select stock. */
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(strcmp(s_module_path, "controller/brew/algorithm.so") == 0);
    setup_runtime(false);
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(strcmp(s_module_path, "controller/brew/algorithm.so") == 0);
}

static void test_short_brew_button_starts_staged_path_with_heat_off(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    s_staged_selected = true;
    s_staged_pump_off = true;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    s_control_core_enabled = true;
    assert(coffee_control_open_with_role(&s_control_core, TEST_SESSION, "runtime-test",
        "profile-test", 7U, (uint64_t)s_now_us, 60000U, true) == COFFEE_CONTROL_OK);
    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) == COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_command_t disable_heat = {0};
    disable_heat.kind = COFFEE_BREW_CMD_STEAM_CONFIGURE;
    disable_heat.config = config();
    assert(coffee_brew_runtime_command(&disable_heat, 100, &status) ==
           COFFEE_BREW_RESULT_OK);

    submit_native_brew_request_with_path_renewal();
    assert(s_lifecycle_requests == 1 && s_lifecycle_admissions == 1);
    assert(s_lifecycle_starts == 1 &&
           s_native_request_snapshot.profile_kind == COFFEE_RECIPE_STAGES);
    uint8_t lcc[5], forwarded[5];
    coffee_control_event_t captured = {0};
    make_composition_lcc_off(lcc);
    assert(forward_composition_frame(COFFEE_DIR_LCC_TO_GICAR, lcc, sizeof(lcc), forwarded, &captured));
    assert((forwarded[2] & 0x30U) == 0x20U && s_pump_on_programs == 0);
    s_staged_pump_off = false;
    snprintf(s_shot_live.shot_id, sizeof(s_shot_live.shot_id), "schedule-shot");
    s_shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    s_shot_live.start_monotonic_us = (uint64_t)s_now_us;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_staged_decisions > 1 && status.brew_path_pump_on &&
           status.brew_path_valve_on && status.control_mode == 0);
    s_now_us += 1000;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(strcmp(status.reason, "native_brewing_temperature_override_off") == 0);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_lifecycle_stops == 1 && strcmp(status.reason, "manual_stop") == 0);
    assert(status.last_stop.first_pump_on_us > status.last_stop.requested_monotonic_us);
    assert(!status.brew_path_pump_on && !status.brew_path_valve_on);
}

static void test_disabling_brew_heat_preserves_native_path_until_stop(void) {
    start_controlled_shot();
    const uint32_t stops_before = s_lifecycle_stops;
    const uint32_t path_programs_before = s_path_program_calls;
    const uint32_t releases_before = s_release_calls;
    coffee_brew_command_t request = {0};
    request.kind = COFFEE_BREW_CMD_STEAM_CONFIGURE;
    request.config = config();
    request.brew_enabled = 0;
    request.steam_enabled = 0;
    coffee_brew_status_t status = {0};
    assert(coffee_brew_runtime_command(&request, 100, &status) ==
           COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_status(&status);
    assert(s_release_calls == releases_before + 1U);
    assert(s_lifecycle_stops == stops_before);
    assert(s_path_program_calls == path_programs_before);
    assert(status.brew_path_owner_active && status.brew_path_pump_on &&
           status.brew_path_valve_on && s_input.pump && s_input.valve);

    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.brew_button = 1;
    s_input.brew_rise_rx_us = (uint64_t)s_now_us;
    push_gicar_event(true, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(s_lifecycle_stops == stops_before + 1U);
    assert(s_lifecycle_terminal_status == COFFEE_SHOT_COMPLETE);
    assert(!status.brew_path_owner_active && !status.brew_path_pump_on &&
           !status.brew_path_valve_on);
}

static void test_fresh_measured_overshoot_brakes_model_feedback(void) {
    start_controlled_shot();
    s_model_feedback_mode = true;
    s_now_us += 100000;
    refresh_fresh_sample((uint64_t)s_now_us);
    s_input.sensor_temperature_c = 120.0f;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_status_t status = {0};
    coffee_brew_runtime_status(&status);
    assert(s_last_plugin_sensor_temperature > 118.0f);
    assert(status.pid_demand < 0.0f && status.total_demand == 0.0f &&
           s_last_program_on_us == 0U);
}

static void test_output_stop_admission_preserves_control_deadline(void) {
    s_now_us = 1000000;
    setup_runtime(true);
    s_control_core_enabled = true;
    fill_input((uint64_t)s_now_us, COFFEE_MACHINE_TIMER_READY);
    assert(coffee_control_open_with_role(&s_control_core, TEST_SESSION,
        "runtime-test", "profile-test", 7U, (uint64_t)s_now_us,
        60000U, true) == COFFEE_CONTROL_OK);

    coffee_brew_status_t status = {0};
    assert(command(COFFEE_BREW_CMD_REPLACE, &status) ==
           COFFEE_BREW_RESULT_OK);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    coffee_brew_runtime_host_test_task_once();
    submit_native_brew_request_with_path_renewal();
    assert(s_lifecycle_starts == 1 && s_input.pump && s_input.valve);

    /* Establish a renewed claim, then one deadline just before the renewal
     * threshold. The next deadline admits the real shot's stop settings. */
    s_now_us += 200000U;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    const uint32_t renewals = s_button_renew_calls;
    assert(renewals != 0U);

    s_now_us += 199999U;
    refresh_fresh_sample((uint64_t)s_now_us);
    coffee_brew_runtime_host_test_task_once();
    assert(s_button_renew_calls == renewals);
    s_now_us += 200000U;
    refresh_fresh_sample((uint64_t)s_now_us);
    configure_output_stop("lease-command-shot", 0, 0, 0);

    /* The old command-only pass left a 600 ms gap and expired the real
     * control-core claim here, despite fresh telemetry and no stop decision. */
    s_now_us += 200001U;
    refresh_fresh_sample((uint64_t)s_now_us);
    push_gicar_event(false, false, false);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    if (!status.armed) fprintf(stderr, "command deadline failure: %s\n", status.reason);
    assert(status.armed && status.engaged && s_input.pump && s_input.valve);
    assert(status.output_stop_state == 1 && status.output_stop_decision_us == 0);
    assert(s_lifecycle_stops == 0);
}

int main(void) {
    setup_runtime(true);
    const uint32_t heap_before_cycle = s_heap_allocations;
    const uint32_t locks_before_cycle = s_management_mutex_takes;
    const uint32_t periods_before_cycle = s_task_period_calls;
    coffee_brew_runtime_host_test_task_once();
    assert(s_heap_allocations == heap_before_cycle);
    assert(s_management_mutex_takes == locks_before_cycle);
    assert(s_task_period_calls == periods_before_cycle + 1U);
    assert(s_last_task_period_ticks == 200U);
    test_output_stop_admission_preserves_control_deadline();
    test_module_source_is_explicit_and_not_retained();
    test_event_backlog_keeps_original_request_lifecycle();
    test_cleaning_handoff_with_water_held();
    test_ready_hold_flush_releases_and_rearms_tap_and_hold();
    test_idle_session_renewal_and_terminal_expiry();
    test_cached_signal_timestamps_age_in_runtime();
    test_cancelled_loading_request_never_starts_late();
    test_loading_completion_skips_cached_real_pid_sample();
    test_thermal_history_retains_delay_grid_at_10ms_cycles();
    test_ramp_horizon_latches_once_from_recipe_flow_target();
    test_learned_model_is_frozen_then_promoted_between_requests();
    test_post_cup_reported_flow_drives_actual_water_history();
    test_one_trace_fit_recovers_known_gain_and_delay();
    test_cycle_metrics_include_bridge_waits_not_plugin_only();
    test_repeated_fresh_sample_renews_owner_without_plugin_step();
    test_duty_updates_keep_window_origin_and_cover_extremes();
    test_disarm_and_post_step_epoch_rejection();
    test_ring_retention_counter_does_not_block_active_control();
    test_active_press_during_ring_gap();
    test_saturated_event_sequence_reports_failed_pushes();
    test_lcc_timer_does_not_end_native_shot();
    test_transient_steam_and_hot_water_events_block_control();
    test_steam_pid_uses_raw_target_and_survives_held_water();
    test_steam_pid_releases_on_stale_input_and_mode_exit();
    test_preheat_uses_selected_recipe_target_minus_one_with_e();
    test_preheat_cold_epoch_waits_for_history_then_uses_learned_model();
    test_preheat_cooling_handoff_closes_the_thermal_loop();
    test_preheat_coast_forecast_includes_queue_and_lag_tail();
    test_cold_preheat_rearm_consumes_started_epoch_boost();
    test_preheat_is_disabled_by_default_and_releases_unsafe_input();
    test_preheat_hands_off_to_brew_on_release();
    test_preheat_disable_steam_and_cleaning_transitions();
    test_preheat_timer_scope_recipe_change_and_off_resume();
    test_preheat_releases_for_hot_water_and_resumes_after_exit();
    test_cleaning_releases_override_and_rearms_following_shot();
    test_original_path_edge_does_not_change_native_thermal_plan();
    test_native_manual_stop_ends_owned_path();
    test_timing_gap_and_module_error_recover_for_next_shot();
    test_native_preinfusion_bloom_resume_manual_and_fault_stop_compose();
    test_weight_stop_routes_directly_to_native_owner();
    test_output_stop_runs_in_brew_cycle();
    test_manual_press_wins_with_full_event_batch();
    test_heater_loss_preserves_extraction();
    test_staged_cycle_prioritizes_whole_shot_yield_and_releases_path();
    test_output_stop_recovers_observations_and_refused_off();
    test_reset_does_not_rearm_active_native_path();
    test_original_lcc_event_does_not_override_output_path_snapshot();
    test_disabling_brew_heat_preserves_native_path_until_stop();
    test_short_brew_button_starts_staged_path_with_heat_off();
    test_fresh_measured_overshoot_brakes_model_feedback();
    puts("PASS production brew_runtime: ring cursor, gaps, transient safety, leases, disarm");
    return 0;
}
