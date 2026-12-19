extern "C" void set_shot_store_health(uint8_t state, const char *error) {
    bool ready_changed = false;
    portENTER_CRITICAL(&s_lock);
    ready_changed = s_status.shot_store_state != state;
    s_status.shot_store_state = state;
    coffee_text_copy(s_status.shot_store_error, sizeof(s_status.shot_store_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
    if (ready_changed) coffee_data_plane_control_owner_wake_ui();
}

#include "data_plane_record_queue.inc.hpp"
