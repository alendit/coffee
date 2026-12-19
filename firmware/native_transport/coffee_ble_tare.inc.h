// Synchronous adapter. Rust owns the disposition and the admission rules.
// No radio writes or recording calls run inside the owner lock.

#ifdef COFFEE_BLE_ATT_RX_DIAG
static bool tare_busy_locked(void) {
    return coffee_tare_step(COFFEE_TARE_CMD_BUSY, NULL, NULL);
}
#endif

static void tare_quality(const coffee_tare_view_t *view, uint8_t reason,
                         uint64_t at_us, int32_t result) {
    coffee_submit_scale_quality(reason, at_us, view->generation, view->sequence,
        view->address_type, view->address, view->id, result);
}

bool coffee_scale_enqueue_tare_locked(uint32_t ticket, uint32_t acknowledged, bool automatic) {
    const owner_request_t request = {
        .kind = REQUEST_TARE, .shot_start_tare = automatic, .tare_id = ticket,
        .acknowledge_tare_id = acknowledged,
    };
    return request_queue && xQueueSend(request_queue, &request, 0) == pdTRUE;
}
