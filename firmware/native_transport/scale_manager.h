#pragma once
#include "bookoo_scale.h"
#include "bookoo_scale_gatt.h"

// The manager only lends buffers for the duration of a call. Radio callbacks
// and UI requests are copied into separate, bounded FreeRTOS queues.
#define COFFEE_RADIO_REQUESTS 4U
#define COFFEE_RADIO_CALLBACKS 16U
#define COFFEE_RADIO_BEGIN 1U
#define COFFEE_RADIO_INIT 2U
#define COFFEE_RADIO_FENCE 3U
#define COFFEE_RADIO_HOST_START 6U
#define COFFEE_RADIO_PARK 8U
#define COFFEE_RADIO_DEADLINES 9U
#define COFFEE_RADIO_WAIT 10U
#define COFFEE_RADIO_TIMER_WRITE 13U
#define COFFEE_RADIO_REQUEST 14U
#define COFFEE_RADIO_CALLBACK 15U
#define COFFEE_RADIO_CONNECT 16U
#define COFFEE_RADIO_TIMEOUTS 17U
#define COFFEE_RADIO_DETACH 18U
#define COFFEE_RADIO_RECORD 19U
#define COFFEE_RADIO_REARM 21U

#define COFFEE_RADIO_TERMINATE 22U
#define COFFEE_RADIO_READBACK 24U
#define COFFEE_RADIO_EXCHANGE_PROBE 25U
#define COFFEE_RADIO_DEQUEUE 32U
#define COFFEE_RADIO_REARM_CALLBACKS 33U
#define COFFEE_RADIO_CLOCK 26U
#define COFFEE_RADIO_SCAN 27U
#define COFFEE_RADIO_ADDRESS 28U
#define COFFEE_RADIO_STOP_SCAN 29U
#define COFFEE_RADIO_STOP_SELECT 30U
#define COFFEE_RADIO_WRITE_TARE 31U

#define COFFEE_RADIO_RX_SETUP 7U
#define COFFEE_RADIO_RX_PEER 8U
#define COFFEE_RADIO_RX_SERVICE 9U
#define COFFEE_RADIO_RX_CHARACTERISTIC 10U
#define COFFEE_RADIO_RX_DESCRIPTOR 11U
#define COFFEE_RADIO_RX_WRITE 12U
#define COFFEE_RADIO_SUBSCRIBE_WRITE 1U
#define COFFEE_RADIO_TARE_WRITE 2U
#define COFFEE_RADIO_TIMER_RECEIPT 3U
#define COFFEE_RADIO_PROBE_WRITE 4U
#define COFFEE_RADIO_PROBE_DESC 1U

// The request queue and its receipt share owner_mux. Planning a request
// cannot change the prior disposition if the queue rejects the send.
#define COFFEE_TARE_CMD_READ 1U
#define COFFEE_TARE_CMD_PLAN 2U
#define COFFEE_TARE_CMD_ENQUEUED 3U
#define COFFEE_TARE_CMD_SUBMIT 4U
#define COFFEE_TARE_CMD_RECEIPT 5U
#define COFFEE_TARE_CMD_OBSERVE 6U
#define COFFEE_TARE_CMD_LOST 7U
#define COFFEE_TARE_CMD_BUSY 8U

typedef struct {
    uint64_t now_us, received_us;
    uint32_t ticket, generation, sequence;
    int32_t result, weight;
    uint8_t valid, automatic, address_type, address[6];
} coffee_tare_input_t;

typedef struct {
    uint64_t started_us, completed_us, deadline_us;
    uint32_t id, acknowledged, generation, sequence;
    int32_t result;
    uint8_t state, pending, address_type, address[6], payload[6];
} coffee_tare_view_t;

// The manager classifies raw GATT callbacks against one locked snapshot.
// Driver completions carry their original generation, never a borrowed link.
typedef struct {
    uint16_t channel;
    uint8_t kind, subkind;
} coffee_radio_source_t;
#define COFFEE_RADIO_LINK_BEGIN 1U
#define COFFEE_RADIO_LINK_MTU 2U
#define COFFEE_RADIO_LINK_PEER 3U
#define COFFEE_RADIO_LINK_SERVICE 4U
#define COFFEE_RADIO_LINK_CHARACTERISTIC 5U
#define COFFEE_RADIO_LINK_DESCRIPTOR 6U
#define COFFEE_RADIO_LINK_SUBSCRIBE 7U
#define COFFEE_RADIO_LINK_DISCONNECT 8U
#define COFFEE_RADIO_PROBE_BEGIN 9U
#define COFFEE_RADIO_PROBE_DESCRIPTOR 10U
#define COFFEE_RADIO_PROBE_SUBSCRIBE 11U
#define COFFEE_RADIO_LINK_HOST_RESET 12U
#define COFFEE_RADIO_LINK_SYNC 13U
#define COFFEE_RADIO_LINK_SCAN_COMPLETE 14U
#define COFFEE_RADIO_LINK_DISCOVERY 15U
#define COFFEE_RADIO_LINK_TARE 16U
#define COFFEE_RADIO_LINK_PROBE 17U
#define COFFEE_RADIO_PROBE_MTU_COMPLETE 18U
#define COFFEE_RADIO_LINK_ADVERTISEMENT 19U
#define COFFEE_RADIO_LINK_TERM_FAILURE 20U

typedef struct {
    uint64_t timeout_us;
    int32_t timeout;
    int32_t no_memory;
    int32_t invalid_state;
    int32_t invalid;
    int32_t already;
    int32_t done;
    uint16_t cid;
    uint16_t notify_flag;
    uint16_t write_flag;
    uint16_t service;
    uint16_t notify;
    uint16_t command;
    uint16_t cccd;
} coffee_radio_config_t;

typedef struct {
    uint64_t received_us;
    uint64_t observed_us;
    uint32_t generation;
    uint32_t request_id;
    int32_t status;
    uint16_t connection;
    uint16_t mtu;
    uint16_t uuid;
    uint16_t start;
    uint16_t end;
    uint16_t definition;
    uint16_t value;
    uint16_t source;
    uint16_t properties;
    uint8_t kind;
} coffee_radio_link_t;

typedef struct {
    uint16_t service_start;
    uint16_t service_end;
    uint16_t notify;
    uint16_t notify_definition;
    uint16_t notify_end;
    uint16_t command;
    uint16_t cccd;
    uint16_t command_cccd;
    uint16_t mtu;
} coffee_radio_handles_t;

// Single-consumer FreeRTOS queue. The request id identifies the
// disposition in Rust. No queue item owns a second copy of that state.
typedef struct {
    uint32_t id;
    uint8_t kind;
    uint8_t probe_kind;
    bool automatic;
} coffee_radio_request_t;

typedef struct {
    coffee_radio_config_t config;
    coffee_radio_request_t request;
    coffee_radio_link_t link;
    coffee_radio_source_t source;
    coffee_radio_handles_t handles;
    uint64_t now_us;
    uint64_t trace_deadline;
    uint64_t handoff_first;
    uint64_t handoff_last;
    uint64_t callback_first;
    uint64_t callback_last;
    uint32_t dropped;
    uint32_t lost;
    uint32_t generation;
    uint32_t sequence;
    uint32_t wait_ms;
    int32_t result;
    uint8_t address_type;
    uint8_t address[6];
    bool dial;
    int32_t scan_ms;
    uint8_t own_address_type;
    int8_t rssi;
    uint8_t length;
    uint8_t advertisement[31];
    uint8_t payload[6];
} coffee_radio_turn_t;

#ifdef __cplusplus
extern "C" {
#endif
int coffee_scale_startup(uint8_t command, coffee_radio_turn_t *turn);
int coffee_scale_service(uint8_t command, coffee_radio_turn_t *turn,
    coffee_scale_raw_frame_t *batch, const coffee_shot_scale_event_t *event);
void coffee_scale_lifecycle_enter(void);
#ifndef __XTENSA__
void coffee_scale_handles_locked(const coffee_radio_handles_t *handles);
uint16_t coffee_scale_ready_locked(uint64_t received);
#endif
uint8_t coffee_scale_gatt_status_locked(coffee_radio_handles_t *handles, uint64_t *ready);
int32_t coffee_scale_tare_enter(void);
void coffee_scale_leave(void);
typedef struct {
#ifndef ESP_PLATFORM
    int (*startup)(uint8_t, coffee_radio_turn_t *);
    int (*service)(uint8_t, coffee_radio_turn_t *, coffee_scale_raw_frame_t *,
                   const coffee_shot_scale_event_t *);
#endif
    coffee_scale_gatt_ops_t gatt;
} coffee_radio_driver_t;
void coffee_scale_task(void *driver);
/* Caller holds owner_mux until the detached result has been copied. */
enum { TARE_REFUSED, TARE_FULL, TARE_ACCEPTED, TARE_OFFLINE, TARE_PROBING };
bool coffee_scale_enqueue_tare_locked(uint32_t ticket, bool automatic);
uint8_t coffee_scale_admit_tare_locked(uint32_t acknowledged, uint64_t now, bool automatic,
    coffee_tare_view_t *view);
bool coffee_tare_step(uint8_t, const coffee_tare_input_t *, coffee_tare_view_t *);
#ifdef __cplusplus
}
#endif
