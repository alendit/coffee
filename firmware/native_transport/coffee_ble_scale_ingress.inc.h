bool coffee_ble_brew_timer_event(const coffee_bookoo_timer_event_t *event) {
    if (event == NULL) return false;
    TaskHandle_t task = NULL;
    bool accepted = false;
    portENTER_CRITICAL(&owner_mux);
    if (!initialized || request_queue == NULL || manager_task_handle == NULL ||
        lifecycle.state == COFFEE_SCALE_FAILED) {
        if (event->phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START ||
            event->phase == COFFEE_BOOKOO_TIMER_PHASE_START) {
            coffee_bookoo_timer_skip(&brew_timer_owner, event,
                COFFEE_BOOKOO_TIMER_REASON_OWNER_NOT_READY);
        } else {
            uint32_t generation = brew_timer_owner.status.connection_generation;
            coffee_bookoo_timer_end(&brew_timer_owner, event,
                (uint64_t)esp_timer_get_time(),
                COFFEE_BLE_MTU_SETUP_TIMEOUT_US);
            if (generation != 0)
                coffee_bookoo_timer_connection_lost(&brew_timer_owner,
                    generation, ESP_ERR_INVALID_STATE);
        }
    } else if (coffee_bookoo_timer_event_queue_push(
            &brew_timer_events, event)) {
        accepted = true;
        task = manager_task_handle;
    } else if (event->phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
               coffee_bookoo_timer_end(&brew_timer_owner, event,
                   (uint64_t)esp_timer_get_time(),
                   COFFEE_BLE_MTU_SETUP_TIMEOUT_US)) {
        /* A real machine-end edge must survive a full start/event backlog. */
        accepted = true;
        task = manager_task_handle;
    } else {
        coffee_bookoo_timer_skip(&brew_timer_owner, event,
            COFFEE_BOOKOO_TIMER_REASON_EVENT_QUEUE_FULL);
    }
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

static uint32_t scale_quality_flag(uint8_t reason) {
    switch (reason) {
        case COFFEE_SHOT_SCALE_REASON_MALFORMED:
            return COFFEE_SHOT_SCALE_QUALITY_MALFORMED;
        case COFFEE_SHOT_SCALE_REASON_STALE_GENERATION:
            return COFFEE_SHOT_SCALE_QUALITY_STALE_GENERATION;
        case COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS:
            return COFFEE_SHOT_SCALE_QUALITY_HANDOFF_LOSS;
        case COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS:
            return COFFEE_SHOT_SCALE_QUALITY_CALLBACK_LOSS;
        case COFFEE_SHOT_SCALE_REASON_DISCONNECT:
            return COFFEE_SHOT_SCALE_QUALITY_DISCONNECT;
        case COFFEE_SHOT_SCALE_REASON_HOST_FAILURE:
            return COFFEE_SHOT_SCALE_QUALITY_HOST_FAILURE;
        case COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION:
            return COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
        case COFFEE_SHOT_SCALE_REASON_TARE_REQUEST:
            return 0;
        case COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED:
        case COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE:
        case COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED:
        case COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN:
            return COFFEE_SHOT_SCALE_QUALITY_TARE;
        case COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS:
            return COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS;
        case COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE:
            return COFFEE_SHOT_SCALE_QUALITY_GENERATION_GAP;
        case COFFEE_SHOT_SCALE_REASON_DISCONTINUITY:
            return COFFEE_SHOT_SCALE_QUALITY_DISCONTINUITY;
        case COFFEE_SHOT_SCALE_REASON_GAP:
            return COFFEE_SHOT_SCALE_QUALITY_GAP;
        default:
            return 0;
    }
}

static void submit_scale_quality(uint8_t reason, uint64_t received_us,
                                 uint32_t generation, uint32_t sequence,
                                 uint8_t address_type,
                                 const uint8_t address[6], uint32_t count,
                                 uint32_t request_id, int32_t detail_status) {
    coffee_shot_scale_event_t event = { 0 };
    event.kind = COFFEE_SHOT_SCALE_QUALITY;
    event.reason = reason;
    event.address_type = address_type;
    if (address != NULL) memcpy(event.address, address, sizeof(event.address));
    event.generation = generation;
    event.scale_sequence = sequence;
    event.count = count;
    event.request_id = request_id;
    event.detail_status = detail_status;
    event.quality_flags = scale_quality_flag(reason);
    event.received_us = received_us;
    (void)coffee_data_plane_scale_event(&event);
}

static void submit_scale_loss(uint8_t reason, uint64_t first_us,
                              uint64_t last_us, uint32_t generation,
                              uint32_t sequence, uint8_t address_type,
                              const uint8_t address[6], uint32_t count) {
    coffee_shot_scale_event_t event = { 0 };
    event.kind = COFFEE_SHOT_SCALE_QUALITY;
    event.reason = reason;
    event.address_type = address_type;
    if (address != NULL) memcpy(event.address, address, sizeof(event.address));
    event.generation = generation;
    event.scale_sequence = sequence;
    event.count = count;
    event.quality_flags = scale_quality_flag(reason);
    event.received_us = first_us;
    event.loss_first_us = first_us;
    event.loss_last_us = last_us;
    (void)coffee_data_plane_scale_event(&event);
}

static void submit_scale_frame(const coffee_scale_raw_frame_t *raw,
                               coffee_scale_process_result_t result,
                               const coffee_scale_snapshot_t *snapshot) {
    coffee_shot_scale_event_t event;
    if (coffee_scale_record_event_from_frame(raw, result, snapshot, &event))
        (void)coffee_data_plane_scale_event(&event);
}
