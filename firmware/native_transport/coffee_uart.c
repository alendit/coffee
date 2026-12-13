#include "coffee_text.h"
#include <stdbool.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "hal/uart_ll.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_task.h"
#include "mphalport.h"
#include "py/objtuple.h"
#include "py/objlist.h"
#include "py/objstr.h"
#include "py/runtime.h"
#include "soc/soc_caps.h"

#include "transport_core.h"
#include "machine_profile.h"
#include "control_core.h"
#include "data_plane.h"
#include "display_ui_contract.h"
#include "display_model.h"
#include "py/objint.h"
#include "ready_graph.h"
#include "builtin_protocol.h"
#include "machine_event_subscription.h"
#include "coffee_profile_metrics.h"
#include "coffee_panic_record.h"
#include "shot_json.h"
#include "resource_history.h"
#include "ota_transaction.h"
#include "brew_runtime.h"
#include "clock_sync.h"

extern bool coffee_data_plane_start(void);
extern void coffee_data_plane_set_identity(const char *runtime_id,
                                            const char *profile_revision,
                                            const char *firmware_revision,
                                            const char *transport_revision);
extern void coffee_data_plane_capture(const coffee_capture_record_t *record);
extern void coffee_data_plane_stop_input_run_begin(uint32_t run_generation,
    uint64_t admission_us, uint32_t capture_sequence_cutoff);
extern void coffee_data_plane_stop_input_run_invalidate(uint32_t run_generation);
extern bool coffee_data_plane_stop_input_snapshot(uint32_t run_generation,
    coffee_stop_input_snapshot_t *snapshot);
extern bool coffee_uart_control_auto_stop_cancel(uint32_t owner_id);
extern bool coffee_data_plane_pump_strength_auto_stop_admit(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admitted_us);
extern void coffee_data_plane_preinfusion_stop_failed(
    const char *shot_id, uint32_t generation);
extern bool coffee_data_plane_snapshot(coffee_machine_snapshot_t *snapshot);
extern bool coffee_data_plane_machine_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_machine_event_batch_t *batch);
extern bool coffee_data_plane_status(coffee_data_plane_status_t *status);
extern bool coffee_data_plane_storage_failure_diagnostics(
    coffee_storage_failure_diagnostics_t *diagnostics);
extern uint32_t coffee_data_plane_set_target(float temperature_c);
extern size_t coffee_data_plane_log_files(coffee_log_file_t *files, size_t capacity);
extern uint32_t coffee_data_plane_request_log_range(const char *name,
                                                     uint32_t offset,
                                                     uint16_t length);
extern bool coffee_data_plane_job(uint32_t job_id, coffee_data_job_t *job);

/* The pinned board build includes Cmodules in an unoptimized target as well. */
#pragma GCC optimize ("Os")

#define COFFEE_PORT_MASK ((1U << 0) | (1U << 1))
#define COFFEE_RX_RING_BYTES 512
#define COFFEE_UART_EVENT_QUEUE 8
#define COFFEE_RX_FULL_THRESHOLD 1
#define COFFEE_RX_TIMEOUT_SYMBOLS 1
#define COFFEE_WORKER_STACK_BYTES 5120
#define COFFEE_SUPERVISOR_STACK_BYTES 4096
#define COFFEE_WORKER_TIMEOUT_MS 2500
#define COFFEE_TX_DRAIN_TIMEOUT_MS 500
#define COFFEE_OWNER_API_TIMEOUT_MS 8000
#define COFFEE_OWNER_RETRY_DELAY_MS 100
#define COFFEE_COMMAND_QUEUE_DEPTH 8
#define COFFEE_WORKER_QUEUE_SET_DEPTH \
    (COFFEE_UART_EVENT_QUEUE + COFFEE_COMMAND_QUEUE_DEPTH)
#define COFFEE_UART_EVENT_ATTACH_ATTEMPTS (COFFEE_UART_EVENT_QUEUE + 1U)
#define COFFEE_QUEUE_SET_QUIESCE_ATTEMPTS 4U
#define COFFEE_GENERATED_COMMAND_LIMIT COFFEE_COMMAND_QUEUE_DEPTH
#define COFFEE_COMMAND_RECEIPTS 16
#define COFFEE_TRANSPORT_REVISION "coffee-uart-native-v5"
#ifdef COFFEE_UPSTREAM_MICROPYTHON
#define COFFEE_PORT_REVISION "esp32"
#else
#define COFFEE_PORT_REVISION "uiflow-50e440780492aa847378c7d3477ab912f7063bac"
#endif
#define COFFEE_FIRMWARE_REVISION \
    COFFEE_PORT_REVISION "+mpy-78ff170de9e32c79db6e64d3e33d2bd60002bdcd" \
    "+idf-735507283d5b2f9fb363a1901172dbd9e847945d"
#define COFFEE_CAPTURE_SCHEMA_REVISION 3
#define COFFEE_PROFILE_TASK_CAPACITY 64
#define COFFEE_PROFILE_ROLE_BREW_STORAGE 1
#define COFFEE_PROFILE_ROLE_DISPLAY_UI 2
#define COFFEE_PROFILE_ROLE_WORKSPACE 3
#define COFFEE_PROFILE_ROLE_CONTROL 4
#define COFFEE_PROFILE_ROLE_COUNT 4
#define COFFEE_EVENT_WORKERS_START (1U << 0)
#define COFFEE_EVENT_WORKERS_STOP (1U << 1)
#define COFFEE_EVENT_OWNER_STOP (1U << 2)
#define COFFEE_EVENT_OWNER_FAULT (1U << 3)
/* Match uart_driver_install's mask; quiescence also masks other UART ISR
 * branches that can enqueue events if pattern/frame detection is enabled. */
#if SOC_UART_SUPPORT_WAKEUP_INT
#define COFFEE_UART_DEFAULT_INTR_MASK \
    (UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT | \
     UART_INTR_RXFIFO_OVF | UART_INTR_BRK_DET | \
     UART_INTR_PARITY_ERR | UART_INTR_WAKEUP)
#else
#define COFFEE_UART_DEFAULT_INTR_MASK \
    (UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT | \
     UART_INTR_RXFIFO_OVF | UART_INTR_BRK_DET | UART_INTR_PARITY_ERR)
#endif
#define COFFEE_UART_EVENT_INTR_MASK \
    (COFFEE_UART_DEFAULT_INTR_MASK | UART_INTR_FRAM_ERR | \
     UART_INTR_CMD_CHAR_DET)

extern bool coffee_machine_uart_reserve_native(uint32_t mask);
extern void coffee_machine_uart_release_native(uint32_t mask);

typedef struct {
    uint8_t direction;
    uint8_t reserved[3];
} coffee_worker_arg_t;

typedef struct {
    uint32_t id;
    uint32_t run_generation;
    uint64_t queued_at_us;
    uint8_t direction;
    uint8_t length;
    uint8_t bytes[COFFEE_TRANSPORT_CHUNK_BYTES];
} coffee_generated_command_t;

typedef struct {
    uint32_t id;
    uint16_t requested;
    uint16_t enqueued;
    uint8_t state;
    uint8_t direction;
    uint8_t error;
    uint64_t queued_at_us;
    uint32_t queue_to_tx_fifo_us;
    bool queue_to_tx_fifo_valid;
} coffee_command_receipt_t;

typedef struct {
    coffee_lifecycle_t lifecycle;
    coffee_lifecycle_t published_lifecycle;
    coffee_reservation_t reservation;
    coffee_uart_config_t ports[COFFEE_TRANSPORT_PORTS];
    QueueHandle_t events[COFFEE_TRANSPORT_PORTS];
    QueueHandle_t command_queues[COFFEE_TRANSPORT_PORTS];
    QueueSetHandle_t worker_queue_sets[COFFEE_TRANSPORT_PORTS];
    bool driver_installed[COFFEE_TRANSPORT_PORTS];
    bool event_queue_in_set[COFFEE_TRANSPORT_PORTS];
    bool command_queue_in_set[COFFEE_TRANSPORT_PORTS];
    bool event_sources_quiesced[COFFEE_TRANSPORT_PORTS];
    SemaphoreHandle_t worker_done[COFFEE_TRANSPORT_PORTS];
    SemaphoreHandle_t tx_locks[COFFEE_TRANSPORT_PORTS];
    SemaphoreHandle_t control_lock;
    // Keep the mutex in internal RAM; bulk protocol state is PSRAM-backed.
    coffee_control_core_t *control_core;
    TaskHandle_t workers[COFFEE_TRANSPORT_PORTS];
    TaskHandle_t supervisor;
    EventGroupHandle_t control_events;
    coffee_worker_arg_t worker_args[COFFEE_TRANSPORT_PORTS];
    // The capture history is consumed by the storage task independently of
    // UART start/stop, so retain this PSRAM ring for the module lifetime.
    coffee_capture_ring_t *storage_records;
    uint32_t storage_queue_high_water;
    portMUX_TYPE state_mux;
    portMUX_TYPE capture_mux;
    bool start_committed;
    bool stop_requested;
    uint8_t async_fault;
    uint32_t capture_sequence;
    uint32_t rx_bytes[COFFEE_TRANSPORT_PORTS];
    uint32_t tx_fifo_bytes[COFFEE_TRANSPORT_PORTS];
    coffee_rx_to_tx_histogram_t rx_to_tx_fifo[COFFEE_TRANSPORT_PORTS];
    uint32_t generated_command_count;
    uint32_t generated_bytes_requested[COFFEE_TRANSPORT_PORTS];
    uint32_t generated_bytes_enqueued[COFFEE_TRANSPORT_PORTS];
    uint32_t worker_stack_min_free_bytes[COFFEE_TRANSPORT_PORTS];
    uint32_t target_write_lock_timeouts;
    uint32_t rx_buffer_discarded[COFFEE_TRANSPORT_PORTS];
    uint32_t abandoned_bytes;
    uint32_t read_errors;
    uint32_t rx_overruns;
    uint32_t framing_errors;
    uint32_t parity_errors;
    uint32_t worker_errors;
    uint32_t next_command_id;
    uint32_t run_generation;
    coffee_control_request_ledger_t control_ledger;
    uint8_t control_owned_mask;
    uint8_t startup_prime_monitor_mask;
    uint8_t control_claim_pending_mask;
    uint8_t control_claim_pending_waiters[COFFEE_TRANSPORT_PORTS];
    uint8_t control_inflight_mask;
    coffee_generated_admission_t generated_admission;
    char control_last_session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    uint8_t command_receipt_next;
    coffee_command_receipt_t command_receipts[COFFEE_COMMAND_RECEIPTS];
    char profile_revision[65];
    char runtime_id[65];
} coffee_uart_state_t;

static coffee_uart_state_t coffee_uart = {
    .lifecycle = {
        .state = COFFEE_STATE_STOPPED,
        .tx_drain_complete = true,
    },
    .published_lifecycle = {
        .state = COFFEE_STATE_STOPPED,
        .tx_drain_complete = true,
    },
    .state_mux = portMUX_INITIALIZER_UNLOCKED,
    .capture_mux = portMUX_INITIALIZER_UNLOCKED,
};

#if ( configUSE_TRACE_FACILITY == 1 ) && \
    ( configGENERATE_RUN_TIME_STATS == 1 )
typedef struct {
    UBaseType_t task_id;
    uint8_t role_id;
} coffee_profile_role_binding_t;

static portMUX_TYPE s_profile_guard = portMUX_INITIALIZER_UNLOCKED;
static bool s_profile_busy = false;
static TaskCpuStatus_t *s_profile_rows = NULL;
static uint8_t s_profile_role_by_row[COFFEE_PROFILE_TASK_CAPACITY];
static coffee_profile_role_binding_t s_profile_roles[COFFEE_PROFILE_ROLE_COUNT];
#endif

#define COFFEE_CONTROL_CORE (*coffee_uart.control_core)

static void control_sync_owned_mask(void);
static void control_sync_owned_mask_locked(void);
static void steam_water_prepare_event(const coffee_control_event_t *event);
static void control_claim_pending_sync_mask_locked(void);
static void reset_run_counters(void);
static bool control_session_matches_locked(const char *session_id);
static bool control_commands_settled(uint8_t mask);
static const char *control_action_name(uint8_t action);
static void dict_store_dynamic_key(mp_obj_t dict, const char *key, mp_obj_t value);
static void dict_store(mp_obj_t dict, qstr key, mp_obj_t value);
static mp_uint_t control_integer(mp_obj_t object, mp_uint_t minimum,
                                mp_uint_t maximum, const char *message);

static bool profile_revision_is_hex(const char *value, size_t length) {
    if (length != 64) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        char c = value[i];
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

static void copy_text_arg(char *destination, size_t destination_size,
                          mp_obj_t object, bool is_revision) {
    size_t length;
    const char *value = mp_obj_str_get_data(object, &length);
    if (length == 0 || length >= destination_size ||
        (is_revision && !profile_revision_is_hex(value, length))) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid transport identity"));
    }
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char)value[i] < 0x21 || (unsigned char)value[i] > 0x7e) {
            mp_raise_ValueError(MP_ERROR_TEXT("invalid transport identity"));
        }
    }
    memcpy(destination, value, length);
    destination[length] = '\0';
}

// Only finite Python calls that release the GIL can overlap VM teardown.
// Complete their native work before waiting to re-enter the interpreter.
// The UART workers and native control loop never enter this adapter.
static unsigned binding_calls;

static void binding_leave_vm(void) {
    __atomic_add_fetch(&binding_calls, 1, __ATOMIC_ACQ_REL);
    MP_THREAD_GIL_EXIT();
}

static void binding_return_to_vm(void) {
    __atomic_sub_fetch(&binding_calls, 1, __ATOMIC_RELEASE);
    MP_THREAD_GIL_ENTER();
}

#include "coffee_uart_lifecycle.inc.h"

static const coffee_lifecycle_ops_t coffee_idf_ops = {
    .reserve_both = idf_reserve,
    .install_port = idf_install,
    .create_worker = idf_create_worker,
    .request_stop = idf_request_stop,
    .join_worker = idf_join_worker,
    .drain_tx = idf_drain_tx,
    .delete_driver = idf_delete_driver,
    .release_both = idf_release,
};

#include "coffee_uart_supervisor.inc.h"

static bool flow_debug_capture_enabled;
static bool flow_debug_capture_settings_loaded;
static esp_err_t flow_debug_capture_settings_error;

static const char flow_debug_capture_namespace[] = "coffee_flow_dbg";
_Static_assert(sizeof(flow_debug_capture_namespace) <= NVS_NS_NAME_MAX_SIZE,
    "flow debug capture namespace exceeds NVS limit");

#include "coffee_uart_capture_ring.inc.h"

typedef struct {
    unsigned direction;
    unsigned tx_port;
    coffee_capture_origin_t origin;
    SemaphoreHandle_t lock;
    const uint8_t *bytes;
    uint64_t rx_read_us;
    uint64_t tx_lock_wait_us;
    bool tx_lock_wait_measured;
    bool rx_to_tx_accounted;
    size_t length;
    bool stopped_before_write;
    bool control_owned_rejection;
    bool record_created;
    coffee_capture_record_t record;
    bool has_control_event;
    // Borrowed from the caller through synchronous coffee_forward_serialized_chunk only.
    coffee_control_event_t *control_event;
} coffee_tx_context_t;

#include "coffee_uart_native_worker.inc.h"

#include "coffee_uart_startup.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_start_obj, coffee_uart_start);

#include "coffee_uart_status.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_live_status_obj,
                                 coffee_uart_live_status);

#include "coffee_uart_profile_panic.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_panic_snapshot_obj,
                                 coffee_uart_panic_snapshot);

#include "coffee_uart_command_native.inc.h"
#include "coffee_uart_command_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_command_status_obj,
                                 coffee_uart_command_status);

#include "coffee_machine_session.inc.h"
#include "coffee_uart_data_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_live_data_status_obj,
                                 coffee_uart_live_data_status);

#include "coffee_uart_recipe_snapshot.inc.h"

static portMUX_TYPE coffee_display_ui_parser_mux = portMUX_INITIALIZER_UNLOCKED;
static bool coffee_display_ui_parser_busy;

#include "coffee_uart_display.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_display_capture_release_obj, 2, 2,
    coffee_uart_display_capture_release);

#include "coffee_uart_target_logs.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_resource_history_submit_obj,
                                 coffee_uart_resource_history_submit);

#include "coffee_uart_recipe_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recipe_page_obj,
    3, 4, coffee_uart_recipe_page);

#include "coffee_uart_flow_pump.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_pump_strength_reset_obj,
    2, 2, coffee_uart_pump_strength_reset);

#include "coffee_uart_shot_queries.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_shot_flow_debug_page_obj, 3, 3,
    coffee_uart_shot_flow_debug_page);

#include "coffee_uart_learning.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_temperature_learning_reset_obj, 0, 1,
    coffee_uart_temperature_learning_reset);

#include "coffee_uart_recipe_job.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_job_payload_obj,
    2, 2, coffee_uart_job_payload);

#include "coffee_uart_ota.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_boot_confirm_obj,
                                 coffee_uart_boot_confirm);

#include "coffee_uart_control_native.inc.h"
#include "coffee_uart_control_binding.inc.h"

#include "coffee_uart_brew_ownership.inc.h"

#include "coffee_uart_brew_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_brew_status_obj,
                                 coffee_uart_brew_status);

#include "coffee_uart_system_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_clock_sync_status_obj,
                                 coffee_uart_clock_sync_status);

static const mp_rom_map_elem_t coffee_uart_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_coffee_uart)},
    {MP_ROM_QSTR(MP_QSTR_display_model), MP_ROM_PTR(&coffee_uart_display_model_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_context), MP_ROM_PTR(&coffee_uart_display_context_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_profile), MP_ROM_PTR(&coffee_uart_display_profile_obj)},
    {MP_ROM_QSTR(MP_QSTR_sound_configure),
     MP_ROM_PTR(&coffee_uart_sound_configure_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_sleep_configure),
     MP_ROM_PTR(&coffee_uart_display_sleep_configure_obj)},
    {MP_ROM_QSTR(MP_QSTR_start), MP_ROM_PTR(&coffee_uart_start_obj)},
    {MP_ROM_QSTR(MP_QSTR_stop), MP_ROM_PTR(&coffee_uart_stop_obj)},
    {MP_ROM_QSTR(MP_QSTR_status), MP_ROM_PTR(&coffee_uart_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_uart_capture_settings),
     MP_ROM_PTR(&coffee_uart_uart_capture_settings_obj)},
    {MP_ROM_QSTR(MP_QSTR_flow_debug_capture_settings),
     MP_ROM_PTR(&coffee_uart_flow_debug_capture_settings_obj)},
    {MP_ROM_QSTR(MP_QSTR_live_status),
     MP_ROM_PTR(&coffee_uart_live_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_profile_role),
     MP_ROM_PTR(&coffee_uart_profile_role_obj)},
    {MP_ROM_QSTR(MP_QSTR_profile_snapshot),
     MP_ROM_PTR(&coffee_uart_profile_snapshot_obj)},
    {MP_ROM_QSTR(MP_QSTR_panic_context),
     MP_ROM_PTR(&coffee_uart_panic_context_obj)},
    {MP_ROM_QSTR(MP_QSTR_panic_snapshot),
     MP_ROM_PTR(&coffee_uart_panic_snapshot_obj)},
    {MP_ROM_QSTR(MP_QSTR_data_start), MP_ROM_PTR(&coffee_uart_data_start_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_owner_wake),
     MP_ROM_PTR(&coffee_uart_control_owner_wake_obj)},
    {MP_ROM_QSTR(MP_QSTR_asyncio_wake_main_task),
     MP_ROM_PTR(&coffee_uart_asyncio_wake_main_task_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_owner_wait),
     MP_ROM_PTR(&coffee_uart_control_owner_wait_obj)},
    {MP_ROM_QSTR(MP_QSTR_startup_confirmed),
     MP_ROM_PTR(&coffee_uart_startup_confirmed_obj)},
    {MP_ROM_QSTR(MP_QSTR_snapshot), MP_ROM_PTR(&coffee_uart_snapshot_obj)},
    {MP_ROM_QSTR(MP_QSTR_stop_input_snapshot),
     MP_ROM_PTR(&coffee_uart_stop_input_snapshot_obj)},
    {MP_ROM_QSTR(MP_QSTR_protocol_validate_frame),
     MP_ROM_PTR(&coffee_uart_protocol_validate_frame_obj)},
    {MP_ROM_QSTR(MP_QSTR_protocol_decode_frame),
     MP_ROM_PTR(&coffee_uart_protocol_decode_frame_obj)},
    {MP_ROM_QSTR(MP_QSTR_protocol_decode_signal),
     MP_ROM_PTR(&coffee_uart_protocol_decode_signal_obj)},
    {MP_ROM_QSTR(MP_QSTR_protocol_encode_signal),
     MP_ROM_PTR(&coffee_uart_protocol_encode_signal_obj)},
    {MP_ROM_QSTR(MP_QSTR_protocol_repair_frame),
     MP_ROM_PTR(&coffee_uart_protocol_repair_frame_obj)},
    {MP_ROM_QSTR(MP_QSTR_protocol_make_frame),
     MP_ROM_PTR(&coffee_uart_protocol_make_frame_obj)},
    {MP_ROM_QSTR(MP_QSTR_machine_events),
     MP_ROM_PTR(&coffee_uart_machine_events_obj)},
    {MP_ROM_QSTR(MP_QSTR_machine_events_filtered),
     MP_ROM_PTR(&coffee_uart_machine_events_filtered_obj)},
    {MP_ROM_QSTR(MP_QSTR_touch_events),
     MP_ROM_PTR(&coffee_uart_touch_events_obj)},
    {MP_ROM_QSTR(MP_QSTR_data_status), MP_ROM_PTR(&coffee_uart_data_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_storage_failure_diagnostics),
     MP_ROM_PTR(&coffee_uart_storage_failure_diagnostics_obj)},
    {MP_ROM_QSTR(MP_QSTR_resource_heap_snapshot),
     MP_ROM_PTR(&coffee_uart_resource_heap_snapshot_obj)},
    {MP_ROM_QSTR(MP_QSTR_live_data_status),
     MP_ROM_PTR(&coffee_uart_live_data_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_ui_validate),
     MP_ROM_PTR(&coffee_uart_display_ui_validate_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_ui_publish),
     MP_ROM_PTR(&coffee_uart_display_ui_publish_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_ui_wake),
     MP_ROM_PTR(&coffee_uart_display_ui_wake_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_ready_graph),
     MP_ROM_PTR(&coffee_uart_display_ready_graph_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_rotation_initialize),
     MP_ROM_PTR(&coffee_uart_display_rotation_initialize_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_rotation_request),
     MP_ROM_PTR(&coffee_uart_display_rotation_request_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_capture_request),
     MP_ROM_PTR(&coffee_uart_display_capture_request_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_capture_status),
     MP_ROM_PTR(&coffee_uart_display_capture_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_capture_read),
     MP_ROM_PTR(&coffee_uart_display_capture_read_obj)},
    {MP_ROM_QSTR(MP_QSTR_display_capture_release),
     MP_ROM_PTR(&coffee_uart_display_capture_release_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_target), MP_ROM_PTR(&coffee_uart_set_target_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_target_profile),
     MP_ROM_PTR(&coffee_uart_set_target_profile_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_steam_target_profile),
     MP_ROM_PTR(&coffee_uart_set_steam_target_profile_obj)},
    {MP_ROM_QSTR(MP_QSTR_log_files), MP_ROM_PTR(&coffee_uart_log_files_obj)},
    {MP_ROM_QSTR(MP_QSTR_request_log_range),
     MP_ROM_PTR(&coffee_uart_request_log_range_obj)},
    {MP_ROM_QSTR(MP_QSTR_resource_history_submit),
     MP_ROM_PTR(&coffee_uart_resource_history_submit_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_selected),
     MP_ROM_PTR(&coffee_uart_recipe_selected_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_live_recipe),
     MP_ROM_PTR(&coffee_uart_shot_live_recipe_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_create),
     MP_ROM_PTR(&coffee_uart_recipe_create_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_revise),
     MP_ROM_PTR(&coffee_uart_recipe_revise_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_profile_save),
     MP_ROM_PTR(&coffee_uart_recipe_profile_save_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_archive),
     MP_ROM_PTR(&coffee_uart_recipe_archive_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_select),
     MP_ROM_PTR(&coffee_uart_recipe_select_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_detail),
     MP_ROM_PTR(&coffee_uart_recipe_detail_obj)},
    {MP_ROM_QSTR(MP_QSTR_recipe_page),
     MP_ROM_PTR(&coffee_uart_recipe_page_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump_strength_status),
     MP_ROM_PTR(&coffee_uart_pump_strength_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_pressure_status),
     MP_ROM_PTR(&coffee_uart_pressure_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump_flow_configure),
     MP_ROM_PTR(&coffee_uart_pump_flow_configure_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump_flow_shot_fit),
     MP_ROM_PTR(&coffee_uart_pump_flow_shot_fit_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump_flow_learning_commit),
     MP_ROM_PTR(&coffee_uart_pump_flow_learning_commit_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump_strength_override),
     MP_ROM_PTR(&coffee_uart_pump_strength_override_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump_interface_select),
     MP_ROM_PTR(&coffee_uart_pump_interface_select_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump_strength_reset),
     MP_ROM_PTR(&coffee_uart_pump_strength_reset_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_page),
     MP_ROM_PTR(&coffee_uart_shot_page_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_statistics_page),
     MP_ROM_PTR(&coffee_uart_shot_statistics_page_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_detail),
     MP_ROM_PTR(&coffee_uart_shot_detail_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_review),
     MP_ROM_PTR(&coffee_uart_shot_review_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_samples),
     MP_ROM_PTR(&coffee_uart_shot_samples_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_scale_events),
     MP_ROM_PTR(&coffee_uart_shot_scale_events_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_pressure_events),
     MP_ROM_PTR(&coffee_uart_shot_pressure_events_obj)},
    {MP_ROM_QSTR(MP_QSTR_shot_flow_debug_page),
     MP_ROM_PTR(&coffee_uart_shot_flow_debug_page_obj)},
    {MP_ROM_QSTR(MP_QSTR_recording_samples),
     MP_ROM_PTR(&coffee_uart_recording_samples_obj)},
    {MP_ROM_QSTR(MP_QSTR_recording_scale_events),
     MP_ROM_PTR(&coffee_uart_recording_scale_events_obj)},
    {MP_ROM_QSTR(MP_QSTR_recording_pressure_events),
     MP_ROM_PTR(&coffee_uart_recording_pressure_events_obj)},
    {MP_ROM_QSTR(MP_QSTR_stop_learning_update),
     MP_ROM_PTR(&coffee_uart_stop_learning_update_obj)},
    {MP_ROM_QSTR(MP_QSTR_stop_learning_reset),
     MP_ROM_PTR(&coffee_uart_stop_learning_reset_obj)},
    {MP_ROM_QSTR(MP_QSTR_stop_learning_status),
     MP_ROM_PTR(&coffee_uart_stop_learning_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_stop_learning_completion),
     MP_ROM_PTR(&coffee_uart_stop_learning_completion_obj)},
    {MP_ROM_QSTR(MP_QSTR_temperature_learning_reset),
     MP_ROM_PTR(&coffee_uart_temperature_learning_reset_obj)},
    {MP_ROM_QSTR(MP_QSTR_job), MP_ROM_PTR(&coffee_uart_job_obj)},
    {MP_ROM_QSTR(MP_QSTR_job_payload),
     MP_ROM_PTR(&coffee_uart_job_payload_obj)},
    {MP_ROM_QSTR(MP_QSTR_ota_upload_begin),
     MP_ROM_PTR(&coffee_uart_ota_upload_begin_obj)},
    {MP_ROM_QSTR(MP_QSTR_ota_candidate_restore),
     MP_ROM_PTR(&coffee_uart_ota_candidate_restore_obj)},
    {MP_ROM_QSTR(MP_QSTR_ota_upload_stream),
     MP_ROM_PTR(&coffee_uart_ota_upload_stream_obj)},
    {MP_ROM_QSTR(MP_QSTR_ota_upload_complete),
     MP_ROM_PTR(&coffee_uart_ota_upload_complete_obj)},
    {MP_ROM_QSTR(MP_QSTR_ota_status), MP_ROM_PTR(&coffee_uart_ota_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_ota_activate),
     MP_ROM_PTR(&coffee_uart_ota_activate_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_status),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_provision),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_provision_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_activate),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_activate_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_activate_expected),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_activate_expected_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_http_receive_begin),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_http_receive_begin_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_http_receive_stream),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_http_receive_stream_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_http_receive_complete),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_http_receive_complete_obj)},
    {MP_ROM_QSTR(MP_QSTR_usb_ota_poc_http_receive_abort),
     MP_ROM_PTR(&coffee_uart_usb_ota_poc_http_receive_abort_obj)},
    {MP_ROM_QSTR(MP_QSTR_boot_confirm),
     MP_ROM_PTR(&coffee_uart_boot_confirm_obj)},
    {MP_ROM_QSTR(MP_QSTR_enqueue_command),
     MP_ROM_PTR(&coffee_uart_enqueue_command_obj)},
    {MP_ROM_QSTR(MP_QSTR_command_status),
     MP_ROM_PTR(&coffee_uart_command_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_open),
     MP_ROM_PTR(&coffee_uart_control_open_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_publish),
     MP_ROM_PTR(&coffee_uart_control_publish_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_service),
     MP_ROM_PTR(&coffee_uart_control_service_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_inject),
     MP_ROM_PTR(&coffee_uart_control_inject_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_renew),
     MP_ROM_PTR(&coffee_uart_control_renew_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_close),
     MP_ROM_PTR(&coffee_uart_control_close_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_status),
     MP_ROM_PTR(&coffee_uart_control_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_receipt),
     MP_ROM_PTR(&coffee_uart_control_receipt_obj)},
    {MP_ROM_QSTR(MP_QSTR_control_poll),
     MP_ROM_PTR(&coffee_uart_control_poll_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_configure),
     MP_ROM_PTR(&coffee_uart_brew_configure_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_steam_configure),
     MP_ROM_PTR(&coffee_uart_brew_steam_configure_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_preheat_configure),
     MP_ROM_PTR(&coffee_uart_brew_preheat_configure_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_arm),
     MP_ROM_PTR(&coffee_uart_brew_arm_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_weight_stop),
     MP_ROM_PTR(&coffee_uart_brew_weight_stop_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_output_stop),
     MP_ROM_PTR(&coffee_uart_brew_output_stop_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_disarm),
     MP_ROM_PTR(&coffee_uart_brew_disarm_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_revoke),
     MP_ROM_PTR(&coffee_uart_brew_revoke_obj)},
    {MP_ROM_QSTR(MP_QSTR_brew_status),
     MP_ROM_PTR(&coffee_uart_brew_status_obj)},
    {MP_ROM_QSTR(MP_QSTR_clock_sync_set_connected),
     MP_ROM_PTR(&coffee_uart_clock_sync_set_connected_obj)},
    {MP_ROM_QSTR(MP_QSTR_clock_sync_status),
     MP_ROM_PTR(&coffee_uart_clock_sync_status_obj)},
};
static MP_DEFINE_CONST_DICT(coffee_uart_globals, coffee_uart_globals_table);

const mp_obj_module_t coffee_uart_module = {
    .base = {&mp_type_module},
    .globals = (mp_obj_dict_t *)&coffee_uart_globals,
};

MP_REGISTER_MODULE(MP_QSTR_coffee_uart, coffee_uart_module);
