void record_data_plane_start_allocation_failure(
    const char *stage, const InternalHeapSample &before,
    const InternalHeapSample &after) {
    portENTER_CRITICAL(&s_lock);
    {
        coffee_text_t output_text = coffee_text_begin(s_data_plane_start_error, sizeof(s_data_plane_start_error));
        coffee_text_append(&output_text, "native data-plane allocation failed at ");
        coffee_text_append(&output_text, stage);
        coffee_text_append(&output_text, "; internal free ");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(before.free_bytes), 10, 0, 0);
        coffee_text_append(&output_text, "->");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(after.free_bytes), 10, 0, 0);
        coffee_text_append(&output_text, ", largest ");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(before.largest_block), 10, 0, 0);
        coffee_text_append(&output_text, "->");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(after.largest_block), 10, 0, 0);
    }
    portEXIT_CRITICAL(&s_lock);
    coffee_startup_diagnostics_fail("data_plane_start_allocation_failed",
        "main", s_data_plane_start_error);
}

extern "C" void coffee_failure_shots(uint32_t *depth, uint32_t *high, uint32_t *dropped) {
    *depth = s_shot_event_queue ? uxQueueMessagesWaiting(s_shot_event_queue) : 0;
    portENTER_CRITICAL(&s_lock);
    *high = s_status.shot_queue_high_water;
    *dropped = s_status.shot_queue_dropped;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_failure_volume(uint64_t *total, uint64_t *available) {
    return esp_vfs_fat_info("/sd", total, available) == ESP_OK;
}
