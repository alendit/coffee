#include "display_layout.hpp"

extern "C" bool coffee_data_plane_display_model(coffee_display_model_t *model) {
    if (model == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    const bool available = coffee_display_read_locked(model);
    portEXIT_CRITICAL(&s_lock);
    return available;
}

extern "C" void coffee_data_plane_display_context(const coffee_display_frame_t *frame) {
    if (frame == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    coffee_display_context_locked(frame);
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_display_profile(coffee_display_profile_t *profile) {
    portENTER_CRITICAL(&s_lock);
    *profile = s_display_profile;
    profile->at_us = now_us();
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_display_ui_error(void) {
    portENTER_CRITICAL(&s_lock);
    ++s_status.display_ui_errors;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_start_error(char *buffer,
                                                size_t capacity) {
    if (buffer == nullptr || capacity == 0) return;
    portENTER_CRITICAL(&s_lock);
    coffee_text_copy(buffer, capacity, s_data_plane_start_error);
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_data_plane_display_ui_wake(
    const char *expected_runtime, uint8_t seconds) {
    const uint64_t now = now_us();
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_wake_request_locked(
        expected_runtime, seconds, now, coffee_data_plane_started(), s_display_task_ready);
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_display_rotation_initialize(
    uint8_t rotation) {
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_rotation_init_locked(rotation, coffee_data_plane_started(), s_display_task_ready);
    if (accepted) display_rotation_state_publish_locked(display_rotation_locked());
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_display_rotation_request(uint8_t rotation) {
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_rotation_request_locked(rotation, coffee_data_plane_started());
    TaskHandle_t touch_task = nullptr;
    if (accepted) {
        const auto view = display_rotation_locked();
        if (!view.pending) touch_task = s_touch_task;
        display_rotation_state_publish_locked(view);
    }
    portEXIT_CRITICAL(&s_lock);
    if (touch_task != nullptr) xTaskNotifyGive(touch_task);
    return accepted;
}

extern "C" bool coffee_data_plane_touch_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_touch_event_batch_t *batch) {
    if (batch == nullptr || limit == 0 ||
        limit > COFFEE_TOUCH_EVENT_BATCH_MAX) return false;
    portENTER_CRITICAL(&s_lock);
    const bool result = s_status.touch_input_available && coffee_touch_event_ring_read(
        &s_touch_event_ring, after_sequence, limit, batch);
    if (result) {
        const auto geometry = display_rotation_locked().geometry;
        batch->display_rotation = geometry.rotation;
        batch->display_width = geometry.width;
        batch->display_height = geometry.height;
        batch->display_geometry_generation =
            geometry.generation;
    }
    portEXIT_CRITICAL(&s_lock);
    return result;
}
