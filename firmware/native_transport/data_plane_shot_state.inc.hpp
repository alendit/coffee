

void publish_selected_recipe(const coffee_shot_recipe_t &recipe,
                             const coffee_profile_program_t &program) {
    const float profile_yield = coffee_profile_yield_target(&program);
    portENTER_CRITICAL(&s_lock);
    coffee_recipes_select(&s_recipes, &recipe, &program, profile_yield);
    (void)drive_select(s_pump, recipe, recipe.preinfusion_enabled ?
            recipe.preinfusion_start_percent : recipe.pump_strength_percent);
    portEXIT_CRITICAL(&s_lock);
}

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
    if (state != nullptr) s_stop_learning_state = *state;
    s_stop_learning_loaded = loaded;
    s_stop_learning_pending = coffee_stop_learning_pending(
        s_stop_learning_outstanding);
    coffee_text_copy(s_stop_learning_error, sizeof(s_stop_learning_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void finish_stop_learning_request(const coffee_stop_learning_state_t *state,
                                  bool loaded, const char *error) {
    portENTER_CRITICAL(&s_lock);
    (void)coffee_stop_learning_pending_finish(&s_stop_learning_outstanding);
    if (state != nullptr) s_stop_learning_state = *state;
    s_stop_learning_loaded = loaded || s_stop_learning_loaded;
    s_stop_learning_pending = coffee_stop_learning_pending(
        s_stop_learning_outstanding);
    coffee_text_copy(s_stop_learning_error, sizeof(s_stop_learning_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void set_stop_learning_error(const char *error) {
    finish_stop_learning_request(nullptr, false,
        error == nullptr ? "stop learning write failed" : error);
}

static void copy_temperature_fit_status(
    coffee_temperature_learning_runtime_status_t *destination,
    const coffee_temperature_learning_state_t *source) {
    if (destination == nullptr || source == nullptr) return;
    destination->thermal_model_available = source->thermal_model_available;
    destination->thermal_fit_reason = source->thermal_fit_reason;
    destination->thermal_fit_support_count = source->thermal_fit_support_count;
    destination->heater_gain_micro_c_s = source->heater_gain_micro_c_s;
    destination->heater_delay_ms = source->heater_delay_ms;
    destination->thermal_fit_rmse_milli_c = source->thermal_fit_rmse_milli_c;
    destination->thermal_fit_sample_count = source->thermal_fit_sample_count;
    destination->thermal_fit_delay_grid_index =
        source->thermal_fit_delay_grid_index;
    destination->thermal_fit_recipe_revision =
        source->thermal_fit_recipe_revision;
    coffee_text_copy(destination->thermal_fit_shot_id,
        sizeof(destination->thermal_fit_shot_id), source->thermal_fit_shot_id);
    coffee_text_copy(destination->thermal_fit_recipe_id,
        sizeof(destination->thermal_fit_recipe_id), source->thermal_fit_recipe_id);
}

void set_temperature_learning_status(
    const coffee_temperature_learning_state_t *state, bool loaded,
    const char *error) {
    portENTER_CRITICAL(&s_lock);
    if (state != nullptr) s_temperature_learning_state = *state;
    s_temperature_learning_loaded = loaded;
    s_temperature_learning_pending = coffee_stop_learning_pending(
        s_temperature_learning_outstanding);
    s_temperature_learning_status.loaded = loaded ? 1U : 0U;
    s_temperature_learning_status.pending =
        s_temperature_learning_pending ? 1U : 0U;
    s_temperature_learning_status.reset_pending =
        s_temperature_learning_reset_unresolved ? 1U : 0U;
    s_temperature_learning_status.reset_epoch =
        s_temperature_learning_reset_epoch;
    s_temperature_learning_status.revision =
        s_temperature_learning_state.revision;
    copy_temperature_fit_status(&s_temperature_learning_status,
        &s_temperature_learning_state);
    coffee_text_copy(s_temperature_learning_status.profile_key,
        sizeof(s_temperature_learning_status.profile_key), s_temperature_learning_state.thermal_model_available ?
            s_temperature_learning_state.profile_key : "");
    coffee_text_copy(s_temperature_learning_status.error,
        sizeof(s_temperature_learning_status.error), error == nullptr ? "" : error);
    coffee_text_copy(s_temperature_learning_error, sizeof(s_temperature_learning_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void finish_temperature_learning_request(
    const coffee_temperature_learning_state_t *state, bool loaded,
    bool reset_succeeded, const char *error) {
    portENTER_CRITICAL(&s_lock);
    (void)coffee_stop_learning_pending_finish(
        &s_temperature_learning_outstanding);
    if (state != nullptr) s_temperature_learning_state = *state;
    s_temperature_learning_loaded = loaded || s_temperature_learning_loaded;
    if (reset_succeeded) s_temperature_learning_reset_unresolved = false;
    s_temperature_learning_pending = coffee_stop_learning_pending(
        s_temperature_learning_outstanding);
    s_temperature_learning_status.loaded =
        s_temperature_learning_loaded ? 1U : 0U;
    s_temperature_learning_status.pending =
        s_temperature_learning_pending ? 1U : 0U;
    s_temperature_learning_status.reset_pending =
        s_temperature_learning_reset_unresolved ? 1U : 0U;
    s_temperature_learning_status.reset_epoch =
        s_temperature_learning_reset_epoch;
    s_temperature_learning_status.revision =
        s_temperature_learning_state.revision;
    copy_temperature_fit_status(&s_temperature_learning_status,
        &s_temperature_learning_state);
    coffee_text_copy(s_temperature_learning_status.profile_key,
        sizeof(s_temperature_learning_status.profile_key), s_temperature_learning_state.thermal_model_available ?
            s_temperature_learning_state.profile_key : "");
    coffee_text_copy(s_temperature_learning_error, sizeof(s_temperature_learning_error),
        error == nullptr ? "" : error);
    coffee_text_copy(s_temperature_learning_status.error,
        sizeof(s_temperature_learning_status.error), error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void set_temperature_learning_error(const char *error) {
    finish_temperature_learning_request(nullptr, false, false,
        error == nullptr ? "temperature learning write failed" : error);
}

#include "data_plane_record_queue.inc.hpp"
