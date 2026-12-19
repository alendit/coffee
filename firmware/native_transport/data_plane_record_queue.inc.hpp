// These status copies run under the existing data-plane lock.
extern "C" void coffee_event_publish(uint32_t high, uint32_t dropped, uint32_t generation) {
    s_status.shot_queue_high_water = high;
    s_status.shot_queue_dropped = dropped;
    s_status.shot_loss_generation = generation;
}

extern "C" void coffee_event_drop(uint8_t kind, uint64_t at) {
    s_status.shot_queue_last_drop_event = kind;
    s_status.shot_queue_last_drop_us = at;
}

// The queue handle is stable until the telemetry worker exits.
extern "C" bool coffee_event_available() { return s_shot_event_queue != nullptr; }
extern "C" uint32_t coffee_event_space() { return uxQueueSpacesAvailable(s_shot_event_queue); }

extern "C" bool coffee_event_send(const coffee_shot_event_t *event, uint32_t *depth) {
    if (xQueueSend(s_shot_event_queue, event, 0) != pdTRUE) return false;
    *depth = uxQueueMessagesWaiting(s_shot_event_queue);
    return true;
}

#ifndef ESP_PLATFORM
extern "C" uint32_t coffee_event_lost(const coffee_shot_event_t *);
extern "C" bool coffee_loss_snapshot(coffee_shot_loss_t *);
extern "C" bool coffee_loss_ack(uint32_t, uint32_t);
extern "C" bool coffee_event_emit(coffee_shot_event_t *);
extern "C" void coffee_event_reset();
#endif
