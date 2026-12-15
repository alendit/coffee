#pragma once

#include "pump_worker.h"

struct coffee_port_driver_t {
    void *(*create)(void *);
    void *(*attach)(void *, bool adc);
    int32_t (*remove)(void *);
    int32_t (*destroy)(void *);
    int32_t (*reset_pins)(void *);
    int32_t (*read)(void *, uint8_t reg, uint8_t *value);
    int32_t (*write)(void *, uint8_t reg, uint8_t value);
    int32_t (*probe)(void *, uint16_t address);
    int32_t invalid_state;
};

struct coffee_pump_driver_t {
    coffee_port_driver_t port;
    coffee_pressure_start_conversion_fn start;
    coffee_pressure_read_conversion_fn receive;
    void (*pressure)(const coffee_pressure_status_t *, const coffee_pressure_event_t *);
    uint64_t (*clock)();
    int32_t (*uart)(uint8_t, const uint8_t *, uint32_t);
    int32_t (*selection)(uint8_t);
    void (*power)(coffee_pump_power_t *);
    void (*publish)(const coffee_pump_link_status_t *);
    int32_t (*exchange)(uint8_t, coffee_pump_turn_t *);
};

extern "C" void coffee_pump_task(void *driver);
