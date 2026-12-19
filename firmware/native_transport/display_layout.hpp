#pragma once
// The data-plane driver supplies the clock, PSRAM, locks and detached status.
// The display task never holds the UI mutex while drawing.
extern "C" void coffee_display_geometry_snapshot(coffee_display_geometry_t *out) {
    portENTER_CRITICAL(&s_lock);
    *out = display_rotation_locked().geometry;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void *coffee_layout_allocate(size_t size) {
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void coffee_layout_storage(bool available, uint32_t errors) {
    portENTER_CRITICAL(&s_lock);
    s_status.display_ui_storage_available = available;
    s_status.display_ui_errors += errors;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_layout_lock(bool wait) {
    return s_display_ui_mutex &&
        xSemaphoreTake(s_display_ui_mutex, wait ? portMAX_DELAY : 0) == pdTRUE;
}

extern "C" void coffee_layout_unlock(void) {
    xSemaphoreGive(s_display_ui_mutex);
}

extern "C" void coffee_layout_published(uint32_t generation, uint16_t count) {
    const uint64_t published_at = now_us();
    portENTER_CRITICAL(&s_lock);
    s_status.display_ui_generation = generation;
    s_status.display_ui_command_count = count;
    s_status.display_ui_available = 1;
    s_status.display_ui_stale = 0;
    s_status.display_ui_last_publish_us = published_at;
    portEXIT_CRITICAL(&s_lock);
}
