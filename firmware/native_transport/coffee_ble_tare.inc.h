// Synchronous adapter. Rust owns the disposition and the admission rules.
// No radio writes or recording calls run inside the owner lock.

static bool tare_busy_locked(void) {
    return coffee_tare_step(COFFEE_TARE_CMD_BUSY, NULL, NULL);
}

static void tare_quality(const coffee_tare_view_t *view, uint8_t reason,
                         uint64_t at_us, int32_t result) {
    coffee_submit_scale_quality(reason, at_us, view->generation, view->sequence,
        view->address_type, view->address, view->id, result);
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
    if (!coffee_tare_step(COFFEE_TARE_CMD_PLAN, &input, view))
        return TARE_REFUSED;
    request->tare_id = view->id;
    request->acknowledge_tare_id = view->acknowledged;
    if (request_queue == NULL || xQueueSend(request_queue, request, 0) != pdTRUE)
        return TARE_FULL;
    // The lock spans the zero-wait send and its receipt. No intervening
    // request or callback can change the plan before publication.
    (void)coffee_tare_step(COFFEE_TARE_CMD_ENQUEUED, &input, NULL);
    return TARE_ACCEPTED;
}
