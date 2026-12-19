bool coffee_ble_brew_timer_event(const coffee_bookoo_timer_event_t *event) {
    if (event == NULL) return false;
    TaskHandle_t task = NULL;
    bool accepted = false;
    portENTER_CRITICAL(&owner_mux);
    const bool online = initialized && request_queue != NULL &&
        manager_task_handle != NULL && coffee_scale_lifecycle_state_locked() != COFFEE_SCALE_FAILED;
    accepted = coffee_timer_admit(&brew_timer_owner, &brew_timer_events,
        event, online, (uint64_t)esp_timer_get_time(),
        COFFEE_BLE_MTU_SETUP_TIMEOUT_US, ESP_ERR_INVALID_STATE);
    if (accepted) task = manager_task_handle;
    portEXIT_CRITICAL(&owner_mux);
    if (task != NULL) xTaskNotifyGive(task);
    return accepted;
}

static void queue_callback_event(const callback_event_t *event,
                                 bool advertisement) {
    QueueHandle_t queue = callback_queue;
    callback_event_t stamped = *event;
    if (stamped.received_us == 0)
        stamped.received_us = (uint64_t)esp_timer_get_time();
    if (queue == NULL || xQueueSend(queue, &stamped, 0) != pdTRUE) {
        portENTER_CRITICAL(&owner_mux);
        callback_event_drops++;
        if (advertisement) advertisement_drops++;
        else {
            critical_callback_lost = true;
            critical_callback_event_drops++;
            if (critical_callback_loss_first_us == 0)
                critical_callback_loss_first_us = stamped.received_us;
            critical_callback_loss_last_us = stamped.received_us;
        }
        portEXIT_CRITICAL(&owner_mux);
    }
    wake_manager();
}
