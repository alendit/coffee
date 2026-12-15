#pragma once

#include "pump_worker.h"

// Requests are consumed synchronously under the publication lock.
// A zero generation addresses a live shot. Idle requests carry no shot ID.
#define COFFEE_DRIVE_SELECT 1U
#define COFFEE_DRIVE_OVERRIDE 2U
#define COFFEE_DRIVE_RESET 3U
#define COFFEE_DRIVE_BEGIN 4U
#define COFFEE_DRIVE_END 5U
#define COFFEE_DRIVE_CONFIGURE 6U
#define COFFEE_DRIVE_PROMOTE 7U
#define COFFEE_DRIVE_FLUSH 8U
#define COFFEE_DRIVE_STEAM 9U
#define COFFEE_DRIVE_CHANGE_INTERFACE 10U
#define COFFEE_DRIVE_PREEMPT 11U
#define COFFEE_DRIVE_BLOOM 12U
#define COFFEE_DRIVE_SET_BLOOM_DRIVE 13U
#define COFFEE_DRIVE_RELEASE 14U

typedef struct {
    uint64_t at;
    uint32_t revision, shot_revision, percent;
    float grams, seconds, bloom, pressurized, abort_seconds;
    int32_t pressure;
    uint16_t threshold;
    uint8_t active, start_percent, pressure_valid, pressure_fresh;
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char recipe_id[COFFEE_SHOT_ID_BYTES];
} coffee_drive_request_t;
