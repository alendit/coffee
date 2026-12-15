#pragma once

#include "pump_flow_debug.h"
#include "pressure_sensor.h"

// Single-turn synchronous commands. No callee may retain a pointer.
// A target and debug receipt refer to one generation, even if an updated
// request arrives between sending the command and receiving the ACK.
#define COFFEE_DIMMER_CLOCK_DELAY 1U
#define COFFEE_DIMMER_WAIT 2U
#define COFFEE_DIMMER_TARGET 3U
#define COFFEE_DIMMER_RESERVE 4U
#define COFFEE_DIMMER_ACK 5U
#define COFFEE_DIMMER_FAILED 6U
#define COFFEE_DIMMER_DEBUG 7U
#define COFFEE_DIMMER_CANCEL 8U
#define COFFEE_DIMMER_STARTUP_GATE 9U
#define COFFEE_DIMMER_SWITCH_GATE 10U
#define COFFEE_DIMMER_CLAIM 11U
#define COFFEE_DIMMER_OWNED 12U
#define COFFEE_DIMMER_START 13U
#define COFFEE_DIMMER_RELEASE 14U
#define COFFEE_DIMMER_TAKE 15U
#define COFFEE_DIMMER_CURRENT 16U
#define COFFEE_DIMMER_ISSUE 17U
#define COFFEE_DIMMER_COMMITTED 18U
#define COFFEE_DIMMER_FINISH 19U
#define COFFEE_DIMMER_CANCELLED 20U
#define COFFEE_DIMMER_AVAILABLE 21U
#define COFFEE_DIMMER_STARTUP 22U
#define COFFEE_DIMMER_INSTALL 23U
#define COFFEE_DIMMER_ROUTE 24U
#define COFFEE_DIMMER_FLUSH 25U
#define COFFEE_DIMMER_DELETE 26U
#define COFFEE_DIMMER_TX 27U
#define COFFEE_DIMMER_RX 28U

typedef struct {
    coffee_pump_flow_debug_command_t receipt;
    uint64_t timeout_us;
    uint32_t generation;
    uint8_t mode;
    uint8_t active;
    uint8_t uncertain;
    uint8_t calibrated;
    uint8_t state;
    uint8_t frequency_valid;
    uint8_t frequency;
    uint8_t level_valid;
    uint8_t level;
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char error[COFFEE_PUMP_STRENGTH_ERROR_BYTES];
} coffee_pump_turn_t;

typedef struct {
    uint8_t flags;
    uint8_t expander;
    uint8_t battery;
    uint8_t ts[2];
} coffee_pump_power_t;
