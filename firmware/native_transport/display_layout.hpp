#pragma once
// The data-plane driver supplies the PSRAM, locks and detached geometry.
// The display task never holds the UI mutex while drawing.
extern "C" void coffee_display_geometry_snapshot(coffee_display_geometry_t *out) {
    portENTER_CRITICAL(&s_lock);
    *out = display_rotation_locked().geometry;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void *coffee_layout_allocate(size_t size) {
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" bool coffee_layout_lock(bool wait) {
    return s_display_ui_mutex &&
        xSemaphoreTake(s_display_ui_mutex, wait ? portMAX_DELAY : 0) == pdTRUE;
}

extern "C" void coffee_layout_unlock(void) {
    xSemaphoreGive(s_display_ui_mutex);
}
