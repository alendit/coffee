#include "coffee_text.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "nimble/nimble_port.h"
#include "os/os_mbuf.h"
#include "py/runtime.h"

#include "bookoo_scale.h"
#include "bookoo_scale_timer.h"
#include "bookoo_scale_gatt.h"
#include "bookoo_scale_lifecycle.h"
#include "coffee_ble.h"
#include "data_plane.h"
#ifdef COFFEE_BLE_ATT_RX_DIAG
#include "bookoo_scale_att_diag.h"
#include "bookoo_scale_att_trace.h"
#include "bookoo_scale_link_diag.h"
#endif

#if !defined(CONFIG_BT_NIMBLE_ROLE_CENTRAL) || !CONFIG_BT_NIMBLE_ROLE_CENTRAL
#error "Coffee Bookoo owner requires the NimBLE central role"
#endif
#if !defined(CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL) || \
    !CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL
#error "Coffee Bookoo owner requires the external NimBLE host allocator"
#endif
#if !defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) || \
    !CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
#error "Coffee Bookoo host task stack requires external-stack support"
#endif
#if !defined(configSUPPORT_STATIC_ALLOCATION) || \
    !configSUPPORT_STATIC_ALLOCATION
#error "Coffee Bookoo owner requires checked task and queue creation"
#endif

#define COFFEE_BLE_CALLBACK_QUEUE_DEPTH 16U
#define COFFEE_BLE_REQUEST_QUEUE_DEPTH 4U
#define COFFEE_BLE_MANAGER_STACK_BYTES 4096U
#define COFFEE_BLE_MANAGER_TASK_NAME "coffee_ble"
#define COFFEE_BLE_MANAGER_PRIORITY (configMAX_PRIORITIES - 5U)
#define COFFEE_BLE_HOST_PRIORITY (configMAX_PRIORITIES - 4U)
#define COFFEE_BLE_SCAN_MS 8000
#define COFFEE_BLE_RECONNECT_SCAN_MS 2000
#define COFFEE_BLE_CONNECT_MS 10000
#define COFFEE_BLE_TARE_VERIFY_MS 2500U
#define COFFEE_BLE_SAMPLE_FRESH_MS 1000U
#define COFFEE_BLE_MAX_CANDIDATES 8U
#define COFFEE_BLE_NAME_BYTES 24U
#define COFFEE_BLE_ADV_BYTES 31U
#define COFFEE_BLE_STARTUP_DEADLINE_US 15000000ULL
#define COFFEE_BLE_MTU_SETUP_TIMEOUT_US 5000000ULL
#ifdef COFFEE_BLE_ATT_RX_DIAG
#define COFFEE_BLE_DIAG_NOT_STARTED (-1)
#define COFFEE_BLE_DIAG_PENDING (-2)
#endif

typedef enum {
    EVENT_SYNC = 1,
    EVENT_HOST_RESET,
    EVENT_ADVERTISEMENT,
    EVENT_SCAN_COMPLETE,
    EVENT_CONNECT,
    EVENT_DISCONNECT,
    EVENT_SETUP_MTU_COMPLETE,
    EVENT_PEER_MTU_COMPLETE,
    EVENT_SERVICE,
    EVENT_CHARACTERISTIC,
    EVENT_DESCRIPTOR,
    EVENT_WRITE_COMPLETE,
#ifdef COFFEE_BLE_ATT_RX_DIAG
    EVENT_DIAG_MTU_COMPLETE,
    EVENT_DIAG_TERM_FAILURE,
#endif
} callback_event_kind_t;

typedef enum {
    REQUEST_SCAN = 1,
    REQUEST_SELECT,
    REQUEST_TARE,
#ifdef COFFEE_BLE_ATT_RX_DIAG
    REQUEST_DIAG_PROBE,
#endif
} request_kind_t;

typedef enum {
    WRITE_SUBSCRIBE = 1,
    WRITE_TARE,
    WRITE_BREW_TIMER,
#ifdef COFFEE_BLE_ATT_RX_DIAG
    WRITE_DIAG_COMMAND_SUBSCRIBE,
#endif
} write_kind_t;

#ifdef COFFEE_BLE_ATT_RX_DIAG
typedef enum {
    DESCRIPTOR_NORMAL = 0,
    DESCRIPTOR_COMMAND_PROBE,
} descriptor_kind_t;
#endif

typedef enum {
    GATT_NONE = 0,
    GATT_MTU,
    GATT_SERVICE,
    GATT_ALL_CHARACTERISTICS,
    GATT_CCCD,
    GATT_SUBSCRIBE,
    GATT_READY,
} gatt_phase_t;

typedef enum {
    NOTIFY_REASON_NONE = 0,
    NOTIFY_REASON_NOT_READY,
    NOTIFY_REASON_CONNECTION,
    NOTIFY_REASON_ATTRIBUTE,
    NOTIFY_REASON_NULL_MBUF,
    NOTIFY_REASON_COPY_FAILURE,
    NOTIFY_REASON_HANDOFF_FULL,
} notify_reason_t;

typedef coffee_scale_tare_state_t tare_state_t;
#define TARE_NONE COFFEE_SCALE_TARE_NONE
#define TARE_QUEUED COFFEE_SCALE_TARE_QUEUED
#define TARE_SUBMITTED COFFEE_SCALE_TARE_SUBMITTED
#define TARE_TRANSPORT_COMPLETE COFFEE_SCALE_TARE_TRANSPORT_COMPLETE
#define TARE_VERIFIED COFFEE_SCALE_TARE_VERIFIED
#define TARE_UNKNOWN COFFEE_SCALE_TARE_UNKNOWN

typedef struct {
    uint8_t kind;
    uint8_t subkind;
    uint8_t address_type;
    uint8_t data_length;
    int8_t rssi;
    int32_t status;
    uint16_t conn_handle;
    uint16_t start_handle;
    uint16_t end_handle;
    uint16_t definition_handle;
    uint16_t value_handle;
    uint16_t source_value_handle;
    uint16_t uuid16;
    uint16_t properties;
    uint16_t channel_id;
    uint16_t negotiated_mtu;
    uint32_t scan_generation;
    uint32_t connection_generation;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    uint32_t request_id;
    uint16_t probe_value;
#endif
    uint64_t received_us;
    uint8_t address[6];
    uint8_t data[COFFEE_BLE_ADV_BYTES];
} callback_event_t;

typedef struct {
    uint8_t kind;
    uint8_t candidate_id;
    uint8_t address_type;
    bool shot_start_tare;
    uint8_t address[6];
    uint32_t scan_generation;
    uint32_t tare_id;
    uint32_t acknowledge_tare_id;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    uint32_t probe_id;
    coffee_scale_diag_probe_kind_t probe_kind;
#endif
} owner_request_t;

typedef struct {
    uint8_t address_type;
    uint8_t address[6];
    int8_t rssi;
    bool has_service;
    char name[COFFEE_BLE_NAME_BYTES];
} scale_candidate_t;

static const ble_uuid16_t BOOKOO_SERVICE_UUID = BLE_UUID16_INIT(0x0FFE);
static const ble_uuid16_t BOOKOO_NOTIFY_UUID = BLE_UUID16_INIT(0xFF11);
static const ble_uuid16_t BOOKOO_COMMAND_UUID = BLE_UUID16_INIT(0xFF12);
static const ble_uuid16_t BOOKOO_CCCD_UUID = BLE_UUID16_INIT(0x2902);
static const uint8_t BOOKOO_PLAIN_TARE[] = {0x03, 0x0A, 0x01, 0x00, 0x00, 0x08};

static portMUX_TYPE owner_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE pipeline_mux = portMUX_INITIALIZER_UNLOCKED;
static bool initialized;
static coffee_scale_lifecycle_t lifecycle;
static coffee_scale_gatt_t gatt;
static coffee_scale_handoff_t handoff;
static coffee_scale_processor_t processor;
static coffee_scale_live_t live;
static coffee_bookoo_timer_event_queue_t brew_timer_events;
static coffee_bookoo_timer_owner_t brew_timer_owner;
static uint64_t gatt_ready_at_us;
static StaticQueue_t callback_queue_control;
static StaticQueue_t request_queue_control;
static uint8_t *callback_queue_storage;
static uint8_t *request_queue_storage;
static QueueHandle_t callback_queue;
static QueueHandle_t request_queue;
static TaskHandle_t manager_task_handle;
static TaskHandle_t host_task_handle;
static bool critical_callback_lost;
static uint32_t callback_event_drops;
static uint32_t critical_callback_event_drops;
static uint32_t last_critical_callback_event_drops;
static uint64_t critical_callback_loss_first_us;
static uint64_t critical_callback_loss_last_us;
static uint32_t last_handoff_lost_frames;
static uint32_t advertisement_drops;
static uint32_t scan_generation;
static int32_t last_runtime_error;
static coffee_scale_owner_stage_t last_runtime_stage;
static scale_candidate_t candidates[COFFEE_BLE_MAX_CANDIDATES];
static uint8_t candidate_count;
static bool remembered_device_set;
static ble_addr_t remembered_device;
static bool connecting_device_set;
static ble_addr_t connecting_device;
static bool connected_device_set;
static ble_addr_t connected_device;
static uint16_t connection_handle;
static uint32_t pending_connection_generation;
static coffee_scale_gatt_mtu_evidence_t peer_mtu_evidence;
static uint8_t own_address_type;
static uint16_t notify_callback_handle;
static uint16_t command_value_handle;
static gatt_phase_t gatt_phase;
static uint16_t gatt_service_start_handle;
static uint16_t gatt_service_end_handle;
static uint16_t gatt_notify_definition_handle;
static uint16_t gatt_notify_end_handle;
static uint16_t gatt_cccd_handle;
static uint32_t notify_callback_count;
static uint32_t notify_route_match_count;
static uint32_t notify_route_reject_count;
static uint32_t notify_copy_failure_count;
static uint32_t notify_handoff_failure_count;
static uint16_t last_notify_conn_handle;
static uint16_t last_notify_attr_handle;
static uint16_t last_notify_length;
static notify_reason_t last_notify_reason;
#ifdef COFFEE_BLE_ATT_RX_DIAG
static uint32_t att_notify_ingress_count;
static uint16_t att_notify_ingress_conn_handle;
static uint16_t att_notify_ingress_attr_handle;
static coffee_scale_att_rx_diag_t att_rx_diag;
static coffee_scale_att_trace_t att_trace;
static bool att_trace_storage_allocating;
static bool att_trace_storage_failed;
static uint32_t att_trace_next_capture_id;
static coffee_scale_link_diag_t link_diag;
static int32_t cccd_readback_status = COFFEE_BLE_DIAG_NOT_STARTED;
static int32_t cccd_readback_copy_status;
static uint16_t cccd_readback_length;
static uint16_t cccd_readback_conn_handle;
static uint16_t cccd_readback_attr_handle;
static uint16_t cccd_readback_expected_handle;
static uint32_t cccd_readback_generation;
static uint8_t cccd_readback_value[2];
static bool cccd_readback_started;
static bool cccd_readback_result_seen;
static coffee_scale_diag_probe_t diagnostic_probe;
static uint16_t diagnostic_att_mtu;
static uint16_t diagnostic_command_cccd;

static int coffee_ble_terminate_with_diag(
        uint16_t connection, uint32_t generation,
        coffee_scale_link_diag_origin_t origin, uint8_t reason) {
    int result = ble_gap_terminate(connection, reason);
    uint64_t time_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_link_diag_record_termination(&link_diag, time_us,
        connection, generation, (uint8_t)origin, reason, result);
    portEXIT_CRITICAL(&owner_mux);
    return result;
}
#define COFFEE_BLE_TERMINATE(connection, generation, origin, reason) \
    coffee_ble_terminate_with_diag((connection), (generation), (origin), (reason))
#else
#define COFFEE_BLE_TERMINATE(connection, generation, origin, reason) \
    ble_gap_terminate((connection), (reason))
#endif
static bool scan_active;
static bool scan_is_manual;
static bool disconnect_pending;
static bool termination_pending;
static bool scan_request_pending;
static bool reconnect_deadline_valid;
static uint64_t reconnect_deadline_us;
static bool pending_manual_scan;
static bool pending_selection;
static bool selection_request_pending;
static ble_addr_t pending_device;
static tare_state_t tare_state;
static uint32_t tare_id;
static uint32_t tare_acknowledged_id;
static int32_t tare_transport_status;
static uint64_t tare_started_us;
static uint64_t tare_completed_us;
static uint32_t tare_generation;
static uint32_t tare_sequence_at_transport;
static uint8_t tare_address_type;
static uint8_t tare_address[6];
static uint32_t start_internal_free;
static uint32_t start_internal_largest;
static uint32_t start_psram_free;
static uint32_t start_psram_largest;
typedef struct {
    uint32_t before_free, before_largest, after_free, after_largest;
    int result;
    bool attempted, complete;
} nimble_init_memory_t;
static nimble_init_memory_t nimble_init_memory;
static esp_timer_handle_t startup_timer;
static bool startup_timer_created;
static uint64_t startup_started_us;
static uint64_t stage_started_us;

static void manager_task(void *argument);
static int gap_event(struct ble_gap_event *event, void *argument);
static void startup_deadline_callback(void *argument);
static int gatt_exchange_mtu(void *context, uint16_t connection,
                             uint32_t connection_generation);
static int gatt_discover_service(void *context, uint16_t connection,
                                 uint32_t connection_generation);
static int gatt_discover_characteristics(void *context, uint16_t connection,
                                         uint32_t connection_generation,
                                         uint16_t start, uint16_t end);
static int gatt_discover_descriptors(void *context, uint16_t connection,
                                    uint32_t connection_generation,
                                    uint16_t start, uint16_t end,
                                    uint32_t request_id);
static int gatt_write_cccd(void *context, uint16_t connection,
                           uint32_t connection_generation,
                           uint16_t descriptor, uint32_t request_id);
static const coffee_scale_gatt_ops_t gatt_ops = {
    .exchange_mtu = gatt_exchange_mtu,
    .discover_service = gatt_discover_service,
    .discover_characteristics = gatt_discover_characteristics,
    .discover_descriptors = gatt_discover_descriptors,
    .write_cccd = gatt_write_cccd,
};

/* Caller holds owner_mux; keep the last link's discovered handles out of the
 * next connection's status snapshot. */
static void reset_bookoo_gatt(void) {
    coffee_scale_gatt_init(&gatt, BOOKOO_SERVICE_UUID.value, BOOKOO_NOTIFY_UUID.value,
                           BOOKOO_COMMAND_UUID.value, BOOKOO_CCCD_UUID.value);
}

#include "coffee_ble_event_setup.inc.h"

#include "coffee_ble_scale_ingress.inc.h"

#include "coffee_ble_link_callbacks.inc.h"

#include "coffee_ble_gap_callback.inc.h"

#include "coffee_ble_gatt_callbacks.inc.h"

static const coffee_scale_start_ops_t start_ops = {
    .context = NULL,
    .nimble_init = start_nimble,
    .host_task_start = start_nimble_host_task,
};

#include "coffee_ble_connection_lifecycle.inc.h"

#include "coffee_ble_gatt_setup.inc.h"

#include "coffee_ble_event_processor.inc.h"

#ifdef COFFEE_BLE_ATT_RX_DIAG
static void execute_diagnostic_probe(const owner_request_t *request) {
    uint16_t connection = 0;
    uint32_t generation = 0;
    bool ready = false;
    portENTER_CRITICAL(&owner_mux);
    if (request->kind == REQUEST_DIAG_PROBE &&
        diagnostic_probe.request_id == request->probe_id &&
        diagnostic_probe.kind == request->probe_kind &&
        lifecycle.state == COFFEE_SCALE_READY && live.connected &&
        !disconnect_pending &&
        tare_state != TARE_QUEUED && tare_state != TARE_SUBMITTED &&
        (!cccd_readback_started || cccd_readback_result_seen) &&
        diagnostic_probe.connection == connection_handle &&
        diagnostic_probe.generation == live.generation &&
        coffee_scale_diag_probe_start(&diagnostic_probe, request->probe_id)) {
        connection = connection_handle;
        generation = live.generation;
        ready = true;
    } else if (request->kind == REQUEST_DIAG_PROBE) {
        (void)coffee_scale_diag_probe_reject(&diagnostic_probe,
            request->probe_id, ESP_ERR_INVALID_STATE);
    }
    portEXIT_CRITICAL(&owner_mux);
    if (!ready) return;

    int result;
    if (request->probe_kind == COFFEE_SCALE_DIAG_PROBE_MTU) {
        result = ble_gattc_exchange_mtu(connection, diagnostic_mtu_callback,
            (void *)(uintptr_t)request->probe_id);
    } else {
        result = coffee_scale_gatt_command_probe_begin(&gatt,
            request->probe_id, &gatt_ops);
    }
    if (result != 0) {
        portENTER_CRITICAL(&owner_mux);
        (void)coffee_scale_diag_probe_finish(&diagnostic_probe,
            request->probe_id, connection, generation, result,
            request->probe_kind ==
                COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS ?
                gatt.command_cccd : 0);
        portEXIT_CRITICAL(&owner_mux);
    }
}
#endif

#include "coffee_ble_manager.inc.h"

#include "coffee_ble_status_names.inc.h"

#ifdef COFFEE_BLE_ATT_RX_DIAG
#include "coffee_ble_diagnostic_objects.inc.h"

#include "coffee_ble_att_trace_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_ble_link_diagnostics_obj,
                                 coffee_ble_link_diagnostics);
#endif

#include "coffee_ble_status_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_ble_status_obj, coffee_ble_status);

#include "coffee_ble_start_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_ble_start_obj, coffee_ble_start);

#include "coffee_ble_control_api.inc.h"
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_ble_tare_obj, coffee_ble_tare_with_ack);

static const mp_rom_map_elem_t coffee_ble_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_coffee_ble) },
    { MP_ROM_QSTR(MP_QSTR_configure), MP_ROM_PTR(&coffee_ble_configure_obj) },
    { MP_ROM_QSTR(MP_QSTR_start), MP_ROM_PTR(&coffee_ble_start_obj) },
    { MP_ROM_QSTR(MP_QSTR_status), MP_ROM_PTR(&coffee_ble_status_obj) },
    { MP_ROM_QSTR(MP_QSTR_scan), MP_ROM_PTR(&coffee_ble_scan_obj) },
    { MP_ROM_QSTR(MP_QSTR_select), MP_ROM_PTR(&coffee_ble_select_obj) },
    { MP_ROM_QSTR(MP_QSTR_tare), MP_ROM_PTR(&coffee_ble_tare_obj) },
#ifdef COFFEE_BLE_ATT_RX_DIAG
    { MP_ROM_QSTR(MP_QSTR_probe), MP_ROM_PTR(&coffee_ble_probe_obj) },
    { MP_ROM_QSTR(MP_QSTR_link_diagnostics),
      MP_ROM_PTR(&coffee_ble_link_diagnostics_obj) },
    { MP_ROM_QSTR(MP_QSTR_att_trace_arm),
      MP_ROM_PTR(&coffee_ble_att_trace_arm_obj) },
    { MP_ROM_QSTR(MP_QSTR_att_trace_status),
      MP_ROM_PTR(&coffee_ble_att_trace_status_obj) },
    { MP_ROM_QSTR(MP_QSTR_att_trace_page),
      MP_ROM_PTR(&coffee_ble_att_trace_page_obj) },
    { MP_ROM_QSTR(MP_QSTR_att_trace_stop),
      MP_ROM_PTR(&coffee_ble_att_trace_stop_obj) },
#endif
};
static MP_DEFINE_CONST_DICT(coffee_ble_globals, coffee_ble_globals_table);

const mp_obj_module_t coffee_ble_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&coffee_ble_globals,
};

MP_REGISTER_MODULE(MP_QSTR_coffee_ble, coffee_ble_module);
