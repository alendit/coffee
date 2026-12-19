void set_shot_store_health(uint8_t state, const char *error) {
    bool ready_changed = false;
    portENTER_CRITICAL(&s_lock);
    ready_changed = s_status.shot_store_state != state;
    s_status.shot_store_state = state;
    coffee_text_copy(s_status.shot_store_error, sizeof(s_status.shot_store_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
    if (ready_changed) coffee_data_plane_control_owner_wake_ui();
}

void set_stop_learning_status(const coffee_stop_learning_state_t *state,
                              bool loaded, const char *error) {
    portENTER_CRITICAL(&s_lock);
    coffee_stop_load_locked(loaded ? state : nullptr, error);
    portEXIT_CRITICAL(&s_lock);
}

void set_temperature_learning_status(
    const coffee_temperature_learning_state_t *state, bool loaded,
    const char *error) {
    portENTER_CRITICAL(&s_lock);
    coffee_learning_load_locked(state, loaded, error);
    portEXIT_CRITICAL(&s_lock);
}

#include "data_plane_record_queue.inc.hpp"
