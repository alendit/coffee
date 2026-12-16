#pragma once
#include <stdint.h>

#define COFFEE_METER_STORAGE_BYTES 9232
#define COFFEE_METER_INIT 0
#define COFFEE_METER_HEATER 1
#define COFFEE_METER_SETTLE 2
#define COFFEE_METER_CLEAR 3
#define COFFEE_METER_GRAPH_RESET 4
#define COFFEE_METER_POINT 5
#define COFFEE_METER_SAMPLE 6
#define COFFEE_METER_GAP 7
#define COFFEE_METER_BUTTON 8
#define COFFEE_METER_PUMP 9

// Read-only view borrowed by the publication adapter on the telemetry task.
typedef struct {
    uint64_t graph_timestamps_us[COFFEE_GRAPH_POINTS];
    uint64_t graph_sequence;
    uint64_t graph_at_us;
    uint64_t steam_mode_on_us;
    uint64_t steam_rearm_after_us;
    uint64_t heater_actual_rx_us;
    int16_t graph[COFFEE_GRAPH_POINTS];
    int16_t heater_graph[COFFEE_GRAPH_POINTS];
    uint32_t graph_epoch;
    uint16_t heater_count;
    uint16_t heater_actual_permille;
    int16_t heater_percent;
    uint8_t graph_count;
    uint8_t steam_mode_source;
    uint8_t steam_mode_known;
    uint8_t steam_mode;
    uint8_t steam_button_armed;
    uint8_t lcc_pump_edge_armed;
    uint8_t steam_pump_pending;
} coffee_meter_view_t;

typedef struct {
    uint64_t at;
    uint64_t sensor_at;
    uint32_t fresh_ms;
    float temperature;
    int16_t value;
    int16_t heater;
    uint8_t op;
    bool active;
    bool suppressed;
} coffee_meter_turn_t;

#ifdef __cplusplus
extern "C" bool coffee_telemetry_observe(void *, coffee_meter_view_t *,
                                        const coffee_meter_turn_t *);

class CoffeeMeter final {
    alignas(8) uint8_t history[COFFEE_METER_STORAGE_BYTES] = {};
    coffee_meter_view_t output{};
public:
    CoffeeMeter() { step(COFFEE_METER_INIT); }
    CoffeeMeter(const CoffeeMeter &) = delete;
    CoffeeMeter &operator=(const CoffeeMeter &) = delete;
    const coffee_meter_view_t &view() const { return output; }

    bool step(uint8_t op, uint64_t at = 0, bool active = false,
              bool suppressed = false) {
        const coffee_meter_turn_t turn{
            at, 0, 0, 0, 0, 0, op, active, suppressed};
        return coffee_telemetry_observe(history, &output, &turn);
    }
    void sample(uint64_t at, uint64_t sensor_at, float temperature, uint32_t fresh_ms) {
        const coffee_meter_turn_t turn{
            at, sensor_at, fresh_ms, temperature, 0, 0, COFFEE_METER_SAMPLE, false, false};
        coffee_telemetry_observe(history, &output, &turn);
    }
#ifndef ESP_PLATFORM
    void point(int16_t value, int16_t heater, uint64_t at = 0) {
        const coffee_meter_turn_t turn{
            at, 0, 0, 0, value, heater, COFFEE_METER_POINT, false, false};
        coffee_telemetry_observe(history, &output, &turn);
    }
#endif
};
#endif
