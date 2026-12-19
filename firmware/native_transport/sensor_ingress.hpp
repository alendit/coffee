#pragma once

// The queue copies one complete item before returning. A successful send
// may already have been drained by the time the depth is sampled.
static bool sensor_send(const TelemetryInput &input, uint32_t *depth) {
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    if (!queue || xQueueSend(queue, &input, 0) != pdTRUE) return false;
    *depth = uxQueueMessagesWaiting(queue);
    return true;
}

extern "C" bool coffee_sensor_send_scale(const coffee_shot_scale_event_t *event,
                                           uint32_t *depth) {
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_SCALE;
    input.value.scale = *event;
    return sensor_send(input, depth);
}

extern "C" bool coffee_sensor_send_pressure(const coffee_pressure_event_t *event,
                                              uint32_t *depth) {
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_PRESSURE;
    input.value.pressure = *event;
    return sensor_send(input, depth);
}
