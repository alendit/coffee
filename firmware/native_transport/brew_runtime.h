#ifndef COFFEE_BREW_RUNTIME_H
#define COFFEE_BREW_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "brew_algorithm_abi.h"
#include "steam_temperature_pid.h"
#include "temperature_learning.h"

#define COFFEE_BREW_SESSION_BYTES 64U
#define COFFEE_BREW_OWNER_ID 0x42525701U
#define COFFEE_BREW_BUTTON_OWNER_ID 0x42525702U
#define COFFEE_BREW_OUTPUT_OWNER_ID 0x42525703U
#define COFFEE_BREW_COMMAND_WAIT_MS 5000U

typedef enum {
    COFFEE_BREW_CMD_REPLACE = 1,
    COFFEE_BREW_CMD_CONFIGURE = 2,
    COFFEE_BREW_CMD_ARM = 3,
    COFFEE_BREW_CMD_DISARM = 4,
    COFFEE_BREW_CMD_UNLOAD = 5,
    COFFEE_BREW_CMD_UPDATE_BEGIN = 6,
    COFFEE_BREW_CMD_UPDATE_END = 7,
    COFFEE_BREW_CMD_STEAM_CONFIGURE = 8,
    COFFEE_BREW_CMD_WEIGHT_STOP = 9,
    COFFEE_BREW_CMD_OUTPUT_STOP = 10,
    COFFEE_BREW_CMD_PREHEAT_CONFIGURE = 11,
} coffee_brew_command_kind_t;

typedef struct {
    uint32_t request_id;
    uint8_t kind;
    uint8_t module_from_sd; /* explicit, per-command selection; never persisted */
    uint8_t reserved[2];
    uint32_t epoch;
    uint32_t owner_id;
    uint8_t brew_enabled;
    uint8_t steam_enabled;
    uint8_t preheat_enabled;
    uint8_t reserved2;
    char session_id[COFFEE_BREW_SESSION_BYTES];
    coffee_brew_algorithm_config_t config;
    char stop_shot_id[COFFEE_SHOT_ID_BYTES];
    uint32_t stop_run_generation;
    uint32_t stop_lifecycle_epoch;
    int32_t stop_runout_cg;
    int32_t stop_learned_correction_cg;
    uint32_t stop_delay_ms;
    uint8_t stop_enabled;
    uint32_t stop_scale_generation, stop_connection_generation;
    int32_t stop_target_cg;
} coffee_brew_command_t;

typedef struct {
    uint32_t count;
    uint32_t epoch;
    uint64_t monotonic_us;
    char session_id[COFFEE_BREW_SESSION_BYTES];
    char reason[48];
    char source[64];
} coffee_brew_revocation_t;

typedef struct {
    char reason[64];
    uint64_t monotonic_us;
    uint64_t requested_monotonic_us;
    uint64_t first_pump_on_us;
    uint8_t recorder_started;
} coffee_brew_last_stop_t;

/* Temperatures seen by the admission gate, in display degrees Celsius. */
typedef struct {
    uint64_t requested_us;
    float initial_c, projected_c, target_c;
} coffee_brew_loading_t;

typedef struct {
    uint32_t sequence;
    uint32_t steps;
    uint32_t step_interval_count;
    uint32_t step_overruns;
    uint32_t telemetry_gap_generation;
    uint32_t machine_event_sequence;
    uint32_t machine_event_lost;
    uint32_t command_id;
    uint32_t update_token;
    int32_t command_result;
    uint64_t last_step_us;
    uint64_t max_step_us;
    uint64_t last_cycle_us;
    uint64_t max_cycle_us;
    uint64_t last_bridge_us;
    uint64_t max_bridge_us;
    uint64_t average_interval_us;
    uint32_t sensor_age_ms;
    uint8_t loaded;
    uint8_t module_source; /* 0 absent, 1 image, 2 custom SD module */
    uint8_t armed;
    uint8_t engaged;
    uint8_t phase;
    uint8_t update_reserved;
    uint8_t management_busy;
    uint8_t algorithm_abi_version;
    uint8_t brew_override_enabled;
    uint8_t steam_override_enabled;
    uint8_t preheat_override_enabled;
    uint8_t control_mode;
    float pid_demand;
    float feedforward_demand;
    float total_demand;
    float estimated_flow_ml_s;
    float sensor_temperature_c;
    float steam_target_temperature_c;
    float steam_pid_demand;
    float preheat_target_temperature_c;
    float preheat_pid_demand;
    coffee_temperature_learning_runtime_status_t temperature_learning;
    uint32_t active_heater_gain_micro_c_s;
    uint32_t active_heater_delay_ms;
    char identity[65];
    char reason[64];
    uint8_t active_model_source; /* 0 unavailable, 1 seed, 2 learned */
    uint8_t loading_active;
    uint8_t horizon_latched;
    uint8_t reserved3;
    uint64_t latched_horizon_us;
    coffee_brew_loading_t loading;
    /* Current native path owner output, including the preinfusion pump gate. */
    uint8_t brew_path_owner_active;
    uint8_t brew_path_pump_on;
    uint8_t brew_path_valve_on;
    uint8_t brew_path_flushing;
    /* Live decision evidence; settings and completed-shot learning stay Python. */
    char output_stop_shot_id[COFFEE_SHOT_ID_BYTES];
    uint64_t output_stop_decision_us;
    int64_t output_stop_predicted_mcg; /* -1 when flow prediction is unavailable */
    int32_t output_stop_output_cg;
    int32_t output_stop_flow_cg_s;
    uint32_t output_stop_scale_generation, output_stop_scale_sequence;
    uint64_t output_stop_scale_received_us;
    uint8_t output_stop_state; /* 0 absent, 1 monitoring, 2 requested, 3 failed, 4 inhibited */
    coffee_brew_last_stop_t last_stop;
} coffee_brew_status_t;

typedef enum {
    COFFEE_BREW_RESULT_OK = 0,
    COFFEE_BREW_RESULT_BUSY = 1,
    COFFEE_BREW_RESULT_TIMEOUT = 2,
    COFFEE_BREW_RESULT_UNAVAILABLE = 3,
    COFFEE_BREW_RESULT_FAILED = 4,
} coffee_brew_command_result_t;

#ifdef __cplusplus
extern "C" {
#endif
bool coffee_brew_runtime_start(void);
coffee_brew_command_result_t coffee_brew_runtime_command(
    const coffee_brew_command_t *command, uint32_t timeout_ms,
    coffee_brew_status_t *status);
void coffee_brew_runtime_status(coffee_brew_status_t *status);
void coffee_brew_runtime_revocation(coffee_brew_revocation_t *revocation);
void coffee_brew_runtime_revoke(const char *session_id, const char *reason,
                                const char *source);
uint32_t coffee_brew_runtime_epoch(void);
uint32_t coffee_brew_runtime_stack_min_free_bytes(void);

/* Native UART authority bridge. The task never holds the UART lock while
 * entering plugin code. Claim/program/release use the existing settle fence;
 * renewal only extends expiry under the existing control lock. */
bool coffee_uart_brew_session_valid(const char *session_id);
bool coffee_uart_brew_session_renew(const char *session_id, uint32_t epoch);
bool coffee_uart_brew_claim(const char *session_id, uint32_t owner_id,
                            uint32_t epoch);
bool coffee_uart_brew_program(const char *session_id, uint32_t owner_id,
                              uint32_t epoch, uint64_t origin_us,
                              uint32_t period_us, uint32_t on_us);
bool coffee_uart_brew_renew(const char *session_id, uint32_t owner_id,
                            uint32_t epoch);
void coffee_uart_brew_release(const char *session_id, uint32_t owner_id);
/* Button interception is armed-wide; pump/valve output is request-scoped. */
bool coffee_uart_brew_button_claim(const char *session_id, uint32_t epoch);
bool coffee_uart_brew_button_suppress(const char *session_id, uint32_t epoch);
bool coffee_uart_brew_button_renew(const char *session_id, uint32_t epoch);
void coffee_uart_brew_button_release(const char *session_id);
bool coffee_uart_brew_output_claim(const char *session_id, uint32_t epoch);
bool coffee_uart_brew_output_program(const char *session_id, uint32_t epoch,
                                     bool pump_on, bool valve_on);
bool coffee_uart_brew_output_renew(const char *session_id, uint32_t epoch);
void coffee_uart_brew_output_release(const char *session_id);
bool coffee_uart_brew_cleaning_handoff(const char *session_id,
                                       uint32_t epoch);
#ifdef __cplusplus
}
#endif

/* Private startup calibration pump-bit owner, serialized by native UART2. */
#ifdef __cplusplus
extern "C" {
#endif
bool coffee_uart_startup_prime_claim(uint32_t setup_timeout_us,
                                    uint32_t *generation_out);
bool coffee_uart_startup_prime_start(uint32_t generation, uint32_t on_us);
bool coffee_uart_startup_prime_current(uint32_t generation);
bool coffee_uart_startup_prime_release(uint32_t generation,
                                       bool queue_safe_off);
void coffee_uart_startup_prime_preempt(void);
void coffee_uart_startup_prime_cancel(void);
#ifdef __cplusplus
}
#endif

#endif
