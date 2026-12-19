// Queue observations never run under the data-plane lock.
extern "C" uint32_t coffee_status_shots() {
    return s_shot_event_queue ? uxQueueMessagesWaiting(s_shot_event_queue) : 0;
}

extern "C" uint32_t coffee_status_telemetry() {
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    return queue ? uxQueueMessagesWaiting(queue) : 0;
}

// The book lives for the full boot. The caller only reads it under s_lock.
extern "C" const ShotRecipes *coffee_status_copy_locked(
        coffee_data_plane_status_t *out, bool *ready, uint32_t *overwritten) {
    *out = s_status;
    *ready = s_touch_task_ready;
    *overwritten = s_touch_event_ring.overwritten;
    return &s_recipes;
}
