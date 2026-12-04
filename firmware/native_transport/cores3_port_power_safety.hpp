#ifndef COFFEE_CORES3_PORT_POWER_SAFETY_HPP
#define COFFEE_CORES3_PORT_POWER_SAFETY_HPP

#include <stdint.h>

// AXP2101 TS is connected to BUS_OUT. With no battery, USB VBUS may be
// switched onto BUS_OUT while BUS_EN is low; enabling BUS_EN then risks
// switching away the controller's own supply. Invalid ADC reads fail closed.
static inline bool coffee_core_s3_external_output_unsafe(
    bool status_valid, bool battery_present, bool vbus_present,
    bool bus_en_valid, bool bus_en_latch, bool ts_valid, uint16_t ts_raw) {
    if (!status_valid) return true;
    if (battery_present || !vbus_present) return false;
    if (!bus_en_valid) return true;
    if (bus_en_latch) return false;
    if (!ts_valid || ts_raw >= (0x3fffU - 32U)) return true;
    return ts_raw > 4000U; // 2.0 V at 0.5 mV per LSB.
}

#endif
