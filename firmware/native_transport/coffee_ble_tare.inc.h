// Synchronous adapter. Rust owns the disposition and the admission rules.
// No radio writes or recording calls run inside the owner lock.
static coffee_tare_t tare_owner;

static bool tare_busy_locked(void) {
    return coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_BUSY, NULL, NULL);
}

static void tare_quality(const coffee_tare_view_t *view, uint8_t reason,
                         uint64_t at_us, int32_t result) {
    coffee_submit_scale_quality(reason, at_us, view->generation, view->sequence,
        view->address_type, view->address, view->id, result);
}

static void mark_tare_unknown(int status) {
    coffee_tare_view_t view;
    const coffee_tare_input_t lost = { .result = status };
    portENTER_CRITICAL(&owner_mux);
    bool changed = coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_LOST, &lost, &view);
    portEXIT_CRITICAL(&owner_mux);
    if (changed) tare_quality(&view, COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN,
        (uint64_t)esp_timer_get_time(), status);
}

static void tare_write_receipt(const coffee_radio_link_t *link) {
    coffee_tare_view_t view;
    uint64_t received = link->received_us;
    int result = link->status;
    portENTER_CRITICAL(&owner_mux);
    const coffee_scale_link_view_t radio = coffee_scale_link_locked();
    if (!radio.connected || radio.disconnecting || link->connection != radio.handle ||
        link->generation != radio.generation) {
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    const coffee_tare_input_t receipt = {
        .generation = radio.generation, .sequence = radio.sequence,
        .received_us = received, .result = result,
    };
    bool changed = coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_RECEIPT, &receipt, &view);
    portEXIT_CRITICAL(&owner_mux);
    if (changed) tare_quality(&view, view.state == TARE_TRANSPORT_COMPLETE ?
        COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE :
        COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN, received, view.result);
}

enum { TARE_REFUSED, TARE_FULL, TARE_ACCEPTED };

static int queue_tare_locked(owner_request_t *request, uint64_t at_us,
                             coffee_tare_view_t *view) {
    ble_addr_t selected = { 0 };
    if (!coffee_scale_peer_locked(&selected.type, selected.val))
        (void)coffee_scale_selected_locked(&selected);
    const coffee_scale_link_view_t radio = coffee_scale_link_locked();
    const ble_addr_t *device = &selected;
    coffee_tare_input_t input = {
        .now_us = at_us, .generation = radio.generation, .sequence = radio.sequence,
        .address_type = device->type, .ticket = request->acknowledge_tare_id,
        .automatic = request->shot_start_tare,
    };
    memcpy(input.address, device->val, sizeof(input.address));
    if (!coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_PLAN, &input, view))
        return TARE_REFUSED;
    request->tare_id = view->id;
    request->acknowledge_tare_id = view->acknowledged;
    if (request_queue == NULL || xQueueSend(request_queue, request, 0) != pdTRUE)
        return TARE_FULL;
    // The lock spans the zero-wait send and its receipt. No intervening
    // request or callback can change the plan before publication.
    (void)coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_ENQUEUED, &input, NULL);
    return TARE_ACCEPTED;
}

static void submit_tare(const owner_request_t *request, uint64_t request_now_us) {
    portENTER_CRITICAL(&owner_mux);
    uint16_t handle = command_value_handle;
    const coffee_scale_link_view_t radio = coffee_scale_link_locked();
    uint16_t connection = radio.handle;
    uint32_t connection_generation = radio.generation;
    coffee_tare_view_t view;
    const coffee_tare_input_t submit = {
        .ticket = request->tare_id, .now_us = request_now_us,
    };
    bool ready = coffee_scale_lifecycle_state_locked() == COFFEE_SCALE_READY && radio.connected &&
        coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_SUBMIT, &submit, &view);
    portEXIT_CRITICAL(&owner_mux);
    if (!ready || handle == 0) {
        mark_tare_unknown(ESP_ERR_INVALID_STATE);
        return;
    }
    if (request->shot_start_tare)
        tare_quality(&view, COFFEE_SHOT_SCALE_REASON_TARE_REQUEST,
            request_now_us, (int32_t)view.acknowledged);
    tare_quality(&view, COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED,
        request_now_us, request->shot_start_tare ? COFFEE_SHOT_SCALE_TARE_AT_SHOT_START : 0);
    int result = ble_gattc_write_flat(connection, handle,
        view.payload, sizeof(view.payload),
        tare_write_complete_callback,
        (void *)(uintptr_t)connection_generation);
    if (result != 0) mark_tare_unknown(result);
}
