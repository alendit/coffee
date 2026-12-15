#pragma once

#include "pressure_sensor.h"

// Single synchronous borrower. No adapter retains the task or a driver handle.
struct coffee_port_t;
struct coffee_port_driver_t {
    void (*run)(void *);
    void *(*create)(void *);
    void *(*attach)(void *, bool adc);
    bool (*remove)(void *);
    bool (*destroy)(void *);
    bool (*reset_pins)(void *);
    int32_t (*read)(void *, uint8_t reg, uint8_t *value);
    int32_t (*write)(void *, uint8_t reg, uint8_t value);
    int32_t (*probe)(void *, uint16_t address);
    int32_t invalid_state;
};

extern "C" {
void coffee_pump_task(void *driver);
bool coffee_port_open(coffee_port_t *);
bool coffee_port_close(coffee_port_t *);
bool coffee_port_ready(const coffee_port_t *);
int32_t coffee_port_read(coffee_port_t *, uint8_t reg, uint8_t *value);
int32_t coffee_port_write(coffee_port_t *, uint8_t reg, uint8_t value);
int32_t coffee_port_probe(coffee_port_t *, uint16_t address);
uint64_t coffee_port_wakeup(const coffee_port_t *);
bool coffee_port_sample(coffee_port_t *, coffee_pressure_start_conversion_fn,
    coffee_pressure_read_conversion_fn, uint64_t now_us,
    coffee_pressure_event_t *, coffee_pressure_status_t *);
}
