#pragma once
#include "bookoo_scale.h"

// The manager only lends buffers for the duration of a call. Radio callbacks
// and UI requests are copied into separate, bounded FreeRTOS queues.
#define COFFEE_RADIO_REQUESTS 4U
#define COFFEE_RADIO_CALLBACKS 16U
#define COFFEE_RADIO_BEGIN 1U
#define COFFEE_RADIO_INIT 2U
#define COFFEE_RADIO_FENCE 3U
#define COFFEE_RADIO_INIT_RESULT 4U
#define COFFEE_RADIO_HOST_ALLOWED 5U
#define COFFEE_RADIO_HOST_START 6U
#define COFFEE_RADIO_HOST_RESULT 7U
#define COFFEE_RADIO_PARK 8U
#define COFFEE_RADIO_DEADLINES 9U
#define COFFEE_RADIO_WAIT 10U
#define COFFEE_RADIO_OVERRUN 11U
#define COFFEE_RADIO_TIMER_EVENTS 12U
#define COFFEE_RADIO_TIMER_WRITE 13U
#define COFFEE_RADIO_REQUEST 14U
#define COFFEE_RADIO_CALLBACK 15U
#define COFFEE_RADIO_CONNECT 16U
#define COFFEE_RADIO_TIMEOUTS 17U
#define COFFEE_RADIO_DETACH 18U
#define COFFEE_RADIO_RECORD 19U
#define COFFEE_RADIO_PUBLISH 20U
#define COFFEE_RADIO_REARM 21U

typedef struct {
    uint64_t now_us;
    uint64_t deadlines[5];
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
} coffee_radio_turn_t;

#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    int (*service)(uint8_t command, coffee_radio_turn_t *turn,
                   coffee_scale_raw_frame_t *batch,
                   const coffee_shot_scale_event_t *event,
                   const coffee_scale_snapshot_t *sample);
} coffee_radio_driver_t;
void coffee_scale_task(void *driver);
#ifdef __cplusplus
}
#endif
