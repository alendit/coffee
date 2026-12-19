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
#define COFFEE_DRIVE_QUEUE_INTERFACE 15U
#define COFFEE_DRIVE_STOP_FAILED 16U

typedef struct {
    uint8_t notify, idle_started;
} coffee_drive_effects_t;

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

// Detached views allow hot readers to avoid copying the 536-byte state.
typedef struct {
    uint32_t desired_generation, flow_revision;
    uint8_t shot_active, preinfusion_enabled, idle_control, idle_apply_pending;
    uint8_t interface_busy, active_override, reset_once, desired_valid;
    uint8_t desired_percent, steam_ready;
} coffee_drive_view_t;

typedef struct {
    uint64_t last_sample_us;
    float predicted_flow_g_s;
    uint8_t state;
} coffee_drive_inlet_t;

// Synchronous data-plane snapshots. Only the pump owner can admit or
// cancel a stop. The terminal observation retains its original run.
typedef struct {
    uint8_t pending;
    uint32_t owner_id, run_generation, lifecycle_epoch;
    uint64_t admitted_us;
} coffee_drive_stop_t;

typedef struct {
    uint32_t generation, epoch, observed_generation, observed_epoch;
    uint8_t active, timer, observing, native_timer;
    uint64_t at;
} coffee_drive_run_t;

typedef struct {
    coffee_drive_stop_t stop;
    coffee_shot_preinfusion_t recorded;
    float target;
    char shot_id[COFFEE_SHOT_ID_BYTES];
    uint8_t shot_active, preinfusion_enabled, update_preinfusion;
    uint8_t complete, target_valid, profile_yield_requested;
} coffee_drive_telemetry_t;
