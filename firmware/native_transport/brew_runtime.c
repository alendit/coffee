#include "coffee_text.h"
#include "brew_runtime.h"

#include "brew_elf_check.h"
#include "brew_command_slot.h"
#include "brew_module.h"
#include "native_module_loader.h"
#include "brew_safety.h"
#include "data_plane.h"
#include "machine_event_subscription.h"
#include "coffee_ble.h"
#include "brew_output_stop_decision.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
#include "brew_runtime_host_port.h"
#else
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#endif

#define BREW_TASK_STACK_BYTES 4096U
#define BREW_TASK_PERIOD_MS 200U
#define BREW_CONTROL_MAX_GAP_US 500000ULL
#define BREW_LEASE_MS 500U
#define BREW_RENEW_MS 200U
#define BREW_SESSION_RENEW_MS 20000U
#define BREW_WINDOW_US 1000000ULL
#define BREW_PATH_RENEW_US 200000ULL
#define EM_XTENSA 94U
#define THERMAL_HISTORY_CAPACITY 320U
#define THERMAL_HISTORY_STEP_US 100000ULL
#define THERMAL_MAX_INPUT_AGE_US 500000ULL
#define THERMAL_HEATER_DELAY_SEED_US 17470600U
#define THERMAL_HEATER_TAU_SEED_US 18440800U
#define THERMAL_WATER_DELAY_SEED_US 7344000U
#define THERMAL_WATER_TAU_SEED_US 19628800U
#define THERMAL_CAPACITY_J_K 998.2186313f
#define THERMAL_HEATER_GAIN_C_S 0.8474f
#define THERMAL_IDLE_DUTY 0.0389380531f
#define THERMAL_INLET_C 22.0f

typedef enum {
    BREW_PHASE_STOCK = 0,
    BREW_PHASE_DISARMED = 1,
    BREW_PHASE_WAIT_IDLE = 2,
    BREW_PHASE_WAIT_START = 3,
    BREW_PHASE_WAIT_PATH = 4,
    BREW_PHASE_CLAIM_PENDING = 5,
    BREW_PHASE_CONTROLLING = 6,
    BREW_PHASE_BLOCKED = 7,
    BREW_PHASE_ERROR = 8,
} brew_phase_t;

static const char *TAG = "coffee_brew";
static TaskHandle_t s_task = NULL;
static SemaphoreHandle_t s_management_mutex = NULL;
static coffee_brew_command_t s_command;
static volatile uint32_t s_command_state;
static volatile uint32_t s_epoch;
static portMUX_TYPE s_identity_mux = portMUX_INITIALIZER_UNLOCKED;
/* Rare cancellation metadata shares the existing identity fence. It is kept
 * separate from the runtime task's single-writer status snapshot. */
static coffee_brew_revocation_t s_last_revocation;
static coffee_brew_last_stop_t s_last_stop;
static char s_arm_session[COFFEE_BREW_SESSION_BYTES];
static coffee_brew_status_t s_status;
static volatile uint32_t s_status_sequence;
static coffee_brew_module_t s_module;
static coffee_brew_loader_ops_t s_loader_ops;
static coffee_brew_algorithm_config_t s_config;
static coffee_steam_pid_config_t s_steam_config = {
    140.0f, 0.2f, 0.07f, 12.0f
};
static coffee_steam_pid_state_t s_steam_pid = {};
static coffee_steam_pid_config_t s_preheat_config = {
    0.0f, 0.022f, 0.000075f, 0.0f
};
static coffee_steam_pid_state_t s_preheat_pid = {};
typedef enum {
    PREHEAT_WARMUP_UNDECIDED = 0,
    PREHEAT_WARMUP_HEATING = 1,
    PREHEAT_WARMUP_COASTING = 2,
    PREHEAT_WARMUP_HOLD = 3,
} preheat_warmup_stage_t;
static preheat_warmup_stage_t s_preheat_warmup_stage;
static uint64_t s_preheat_maintenance_until_us;
static uint64_t s_preheat_power_epoch_us;
static uint8_t s_preheat_power_epoch_seen;
static uint8_t s_preheat_cold_sample_pending;
static uint8_t s_preheat_cold_epoch_eligible;
static uint8_t s_configured;
static uint8_t s_armed;
static uint8_t s_brew_enabled;
static uint8_t s_steam_enabled;
static uint8_t s_preheat_enabled;
static uint8_t s_claimed;
static uint8_t s_button_intercept_claimed;
static uint8_t s_output_claimed;
static uint8_t s_path_on;
static uint8_t s_cleaning_handoff_done;
static uint8_t s_update_reserved;
static uint8_t s_idle_ready;
static uint8_t s_shot_active;
static const char *s_pending_shot_stop_reason;
static brew_phase_t s_pending_shot_stop_phase;
static uint8_t s_recorder_started;
static uint8_t s_recorder_terminal_pending;
static uint8_t s_recorder_terminal_kind;
static uint8_t s_recorder_terminal_status;
static uint8_t s_recorder_terminal_close_reason;
static char s_recorder_terminal_reason[COFFEE_SHOT_STOP_REASON_BYTES];
static uint64_t s_recorder_terminal_at_us;
static uint8_t s_flush_active;
static uint32_t s_arm_epoch;
static uint64_t s_request_us;
static uint64_t s_shot_start_us;
static uint64_t s_first_pump_on_us;
static uint64_t s_window_start_us;
static uint64_t s_last_renew_us;
static uint64_t s_last_button_renew_us;
static uint64_t s_last_output_renew_us;
static uint64_t s_last_session_renew_us;
static uint64_t s_last_control_sample_rx_us;
static uint32_t s_gap_generation;
static uint64_t s_last_brew_rise_us;
static uint64_t s_last_resolved_brew_press_us;
static uint32_t s_machine_event_cursor;
static bool s_machine_event_cursor_valid;
static uint32_t s_machine_event_lost_seen;
static bool s_machine_event_lost_seen_valid;
static coffee_machine_event_batch_t *s_machine_event_batch;
static coffee_machine_subscription_baseline_t s_machine_event_baseline;
static uint32_t s_next_command_id;
static uint64_t s_previous_step_end_us;
static uint64_t s_interval_total_us;
static uint32_t s_interval_count;
static uint32_t s_last_heater_on_us;
static bool s_have_heater_program;
static float s_last_plugin_pid_demand;
/* Per-shot settings admitted by the settings/learning owner. Shot lifecycle
 * and stop execution remain in this runtime; there is no second controller. */
static struct {
    int32_t runout_cg, learned_correction_cg, target_cg;
    uint32_t delay_ms, run_generation, lifecycle_epoch;
    bool threshold_reached;
    coffee_ble_output_stop_snapshot_t scale;
} s_output_stop;
typedef struct {
    uint64_t at_us;
    uint16_t heater_permille;
    uint16_t water_mg_s;
    uint8_t heater_valid;
    uint8_t water_valid;
    uint8_t reserved[2];
} thermal_history_slot_t;

typedef struct {
    thermal_history_slot_t history[THERMAL_HISTORY_CAPACITY];
    uint16_t history_head;
    uint16_t history_count;
    uint64_t history_next_us;
    uint64_t last_update_us;
    uint64_t last_sensor_rx_us;
    uint64_t projection_valid_until_us;
    uint64_t request_us;
    uint64_t admission_us;
    uint64_t normal_brew_start_us;
    uint64_t planned_end_us;
    uint32_t heater_delay_us;
    uint32_t heater_tau_us;
    uint32_t water_delay_us;
    uint32_t water_tau_us;
    uint32_t recipe_revision;
    float heater_lag;
    float water_lag_g_s;
    float raw_temperature_c;
    float initial_heater_duty;
    float initial_water_g_s;
    float planned_water_g_s;
    float projected_temperature_c;
    float gain_c_s;
    float target_raw_c;
    float target_output_g;
    float target_time_s;
    float preinfusion_bloom_s;
    float previous_total_demand;
    float previous_applied_duty;
    float projection_base_temperature_c;
    float projection_sensitivity;
    char request_recipe_id[COFFEE_SHOT_ID_BYTES];
    uint8_t initialized;
    uint8_t history_complete;
    uint8_t request_active;
    uint8_t loading_active;
    uint8_t horizon_latched;
    uint8_t previous_applied_valid;
    uint8_t preinfusion_enabled;
    uint8_t projection_valid;
    uint8_t params_initialized;
    uint8_t params_learned;
} thermal_model_state_t;

_Static_assert(sizeof(thermal_history_slot_t) == 16U,
               "thermal history slots must remain compact");
_Static_assert(sizeof(thermal_model_state_t) <= 6000U,
               "thermal model history must remain a fixed small buffer");

static thermal_model_state_t s_thermal_model;
static uint8_t s_bloom_active;
static uint8_t s_started;
static char s_candidate_identity[65];
static coffee_native_module_input_t s_module_input;
static bool s_candidate_from_sd;
static uint64_t s_iteration_bridge_us;
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
static uint32_t s_thermal_projection_calculations;
#endif

static void status_write_begin(void);
static void status_write_end(void);

static void preheat_warmup_consume(void) {
    if (s_preheat_warmup_stage == PREHEAT_WARMUP_HEATING ||
        s_preheat_warmup_stage == PREHEAT_WARMUP_COASTING)
        s_preheat_warmup_stage = PREHEAT_WARMUP_HOLD;
}

static void preheat_warmup_cancel_epoch(void) {
    s_preheat_warmup_stage = PREHEAT_WARMUP_HOLD;
    s_preheat_cold_sample_pending = 0U;
    s_preheat_cold_epoch_eligible = 0U;
}

/* Event-only interlocks are momentary mode buttons. The native timer owns shot
 * completion, and the current brew input owns effective pump/valve state. */
static const coffee_machine_subscription_filter_t s_brew_machine_event_filter = {
    .direction_mask = 0xffU,
    .signal_mask =
        (1U << COFFEE_BUILTIN_SIGNAL_BREW_BUTTON) |
        (1U << COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON) |
        (1U << COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON),
    .kind_mask = COFFEE_MACHINE_FILTER_SIGNAL |
        COFFEE_MACHINE_FILTER_RISING,
    .view = COFFEE_MACHINE_VIEW_BOTH,
};

#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
static uint32_t s_host_slot_ready_checks;
static uint32_t s_host_slot_take_checks;
#define BREW_SLOT_READY() \
    (++s_host_slot_ready_checks, \
     coffee_brew_command_slot_ready(&s_command_state))
#define BREW_SLOT_TAKE() \
    (++s_host_slot_take_checks, \
     coffee_brew_command_slot_take(&s_command_state))
#else
#define BREW_SLOT_READY() coffee_brew_command_slot_ready(&s_command_state)
#define BREW_SLOT_TAKE() coffee_brew_command_slot_take(&s_command_state)
#endif

#include "brew_runtime_thermal_model.inc.h"

#include "brew_runtime_module_loader.inc.h"

typedef struct {
    const char *reason;
    bool gap;
    uint64_t brew_rise_us;
} brew_event_observer_t;

#include "brew_runtime_machine_events.inc.h"

/* Called only by the brew owner task. Bridge time includes native claim,
 * renew, program, release, and their existing settle/lock waits. */
#include "brew_runtime_output_lifecycle.inc.h"

#include "brew_runtime_steam_control.inc.h"
#include "brew_runtime_preheat_control.inc.h"

static void cycle(void) __attribute__((noinline));
#include "brew_runtime_cycle.inc.h"

#include "brew_runtime_api.inc.h"

#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
#include "brew_runtime_host_test.inc.h"

#endif
