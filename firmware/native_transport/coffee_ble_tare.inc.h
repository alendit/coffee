// Synchronous adapter. Rust owns the disposition and the admission rules.
// No radio writes or recording calls run inside the owner lock.
static coffee_tare_t tare_owner;

static bool tare_busy_locked(void) {
    return coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_BUSY, NULL, NULL);
}

static void tare_quality(const coffee_tare_view_t *view, uint8_t reason,
                         uint64_t at_us, int32_t result) {
    submit_scale_quality(reason, at_us, view->generation, view->sequence,
        view->address_type, view->address, 1, view->id, result);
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

static void update_tare_from_snapshot(const coffee_scale_snapshot_t *snapshot,
                                      uint64_t now_us) {
    const coffee_tare_input_t sample = {
        .valid = snapshot->valid, .now_us = now_us, .result = BLE_HS_ETIMEOUT,
        .generation = snapshot->generation, .sequence = snapshot->sequence,
        .received_us = snapshot->received_us, .weight = snapshot->decoded.weight_cg,
    };
    coffee_tare_view_t view;
    portENTER_CRITICAL(&owner_mux);
    bool changed = coffee_tare_step(&tare_owner, COFFEE_TARE_CMD_OBSERVE, &sample, &view);
    portEXIT_CRITICAL(&owner_mux);
    if (!changed) return;
    if (view.state == TARE_VERIFIED)
        tare_quality(&view, COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED, sample.received_us, 0);
    else
        tare_quality(&view, COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN, now_us, view.result);
}

static void tare_write_receipt(uint64_t received, int result) {
    coffee_tare_view_t view;
    portENTER_CRITICAL(&owner_mux);
    const coffee_tare_input_t receipt = {
        .generation = live.sample.generation, .sequence = live.sample.sequence,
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
    const ble_addr_t *device = connected_device_set ? &connected_device : &remembered_device;
    coffee_tare_input_t input = {
        .now_us = at_us, .generation = live.generation, .sequence = live.sample.sequence,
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
    uint16_t connection = connection_handle;
    uint32_t connection_generation = live.generation;
    coffee_tare_view_t view;
    const coffee_tare_input_t submit = {
        .ticket = request->tare_id, .now_us = request_now_us,
    };
    bool ready = lifecycle.state == COFFEE_SCALE_READY && live.connected &&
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
