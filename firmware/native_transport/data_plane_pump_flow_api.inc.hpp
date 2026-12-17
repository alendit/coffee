extern "C" bool coffee_data_plane_stop_learning_status(
    coffee_stop_learning_runtime_status_t *status) {
    if (status == nullptr) return false;
    memset(status, 0, sizeof(*status));
    portENTER_CRITICAL(&s_lock);
    status->loaded = s_stop_learning_loaded;
    status->pending = s_stop_learning_pending;
    status->available = s_stop_learning_state.available;
    status->revision = s_stop_learning_state.revision;
    status->correction_cg = s_stop_learning_state.available ?
        s_stop_learning_state.correction_cg : 0;
    coffee_text_copy(status->profile_key, sizeof(status->profile_key),
        s_stop_learning_state.available ?
            s_stop_learning_state.profile_key : "");
    coffee_text_copy(status->last_trained_shot_id, sizeof(status->last_trained_shot_id),
        s_stop_learning_state.available ?
            s_stop_learning_state.last_trained_shot_id : "");
    coffee_text_copy(status->error, sizeof(status->error), s_stop_learning_error);
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_selected_recipe(
    coffee_shot_recipe_t *recipe) {
    if (recipe == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *recipe = s_recipes.selected().recipe;
    portEXIT_CRITICAL(&s_lock);
    return recipe->id[0] != '\0';
}

extern "C" bool coffee_data_plane_pump_strength_status(
    coffee_pump_strength_status_t *status) {
    if (status == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    coffee_drive_status(&s_pump, status);
    status->link = s_pump_link_status;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_pump_interface_select(
    uint8_t mode, uint32_t expected_idle_generation) {
    bool accepted = false;
    portENTER_CRITICAL(&s_lock);
    const bool machine_idle =
        s_brew_observations.shot_idle_locked(s_status) &&
        s_pump_strength_task != nullptr;
    coffee_drive_request_t request = {};
    request.start_percent = mode;
    request.revision = expected_idle_generation;
    accepted = machine_idle && coffee_drive_command(
        &s_pump, COFFEE_DRIVE_QUEUE_INTERFACE, &request);
    if (accepted) coffee_pump_link_pending(&s_pump_link_status);
    portEXIT_CRITICAL(&s_lock);
    if (accepted) pump_strength_notify_worker();
    return accepted;
}

extern "C" void coffee_data_plane_pump_strength_startup_notify(void) {
    pump_strength_notify_worker();
}

extern "C" bool coffee_data_plane_pump_strength_auto_stop_admit(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admitted_us) {
    char id[COFFEE_SHOT_ID_BYTES] = {};
    if (!coffee_pump_strength_copy_id(id, shot_id)) return false;
    const uint64_t now = now_us();
    const coffee_drive_stop_t request = {0, owner_id, run_generation, lifecycle_epoch, admitted_us};
    portENTER_CRITICAL(&s_lock);
    const auto run = s_brew_observations.drive_run_locked();
    const bool accepted = coffee_drive_admit(&s_pump, id, &request,
        &s_status.shot_live, &run, now);
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_pump_strength_auto_stop_cancel(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch) {
    char id[COFFEE_SHOT_ID_BYTES] = {};
    if (!coffee_pump_strength_copy_id(id, shot_id)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool cancelled = coffee_drive_cancel(&s_pump, id, owner_id, run_generation, lifecycle_epoch);
    portEXIT_CRITICAL(&s_lock);
    return cancelled;
}

extern "C" void coffee_data_plane_preinfusion_stop_failed(
    const char *shot_id, uint32_t generation) {
    coffee_drive_request_t request = {};
    if (!coffee_pump_strength_copy_id(request.shot_id, shot_id)) return;
    request.revision = generation;
    portENTER_CRITICAL(&s_lock);
    (void)coffee_drive_command(&s_pump, COFFEE_DRIVE_STOP_FAILED, &request);
    portEXIT_CRITICAL(&s_lock);
}

static bool pump_manual_command(uint8_t command, uint32_t percent,
    const char *expected_shot_id, uint32_t generation) {
    coffee_drive_request_t request = {};
    if (!pump_drive_id(request.shot_id, expected_shot_id)) return false;
    request.revision = generation;
    request.percent = percent;
    if (command == COFFEE_DRIVE_RESET) request.at = now_us();
    coffee_drive_effects_t effects = {};
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_drive_command(&s_pump, command, &request, &effects);
    portEXIT_CRITICAL(&s_lock);
    if (effects.notify) pump_strength_notify_worker();
    if (effects.idle_started) coffee_uart_startup_prime_cancel();
    return accepted;
}

extern "C" bool coffee_data_plane_pump_strength_override(
    uint32_t percent, const char *expected_shot_id,
    uint32_t expected_idle_generation) {
    return percent <= 100U && pump_manual_command(COFFEE_DRIVE_OVERRIDE, percent,
        expected_shot_id, expected_idle_generation);
}

extern "C" bool coffee_data_plane_pump_strength_reset(
    const char *expected_shot_id, uint32_t expected_idle_generation) {
    return pump_manual_command(COFFEE_DRIVE_RESET, 0,
        expected_shot_id, expected_idle_generation);
}

extern "C" bool coffee_data_plane_pump_flow_configure(
    bool enabled, uint32_t delay_ms, uint32_t expected_revision) {
    if (delay_ms > 5000U) return false;
    coffee_pump_flow_settings_t settings = {};
    portENTER_CRITICAL(&s_lock);
    coffee_pump_view(coffee_drive_state(&s_pump), nullptr, nullptr, nullptr, nullptr, &settings);
    portEXIT_CRITICAL(&s_lock);
    settings.enabled = enabled ? 1U : 0U;
    settings.delay_ms = static_cast<uint16_t>(delay_ms);
    return coffee_data_plane_pump_flow_configure_settings(
        &settings, expected_revision);
}

extern "C" bool coffee_data_plane_pump_flow_configure_settings(
    const coffee_pump_flow_settings_t *settings,
    uint32_t expected_revision) {
    return coffee_data_plane_pump_flow_configure_model(
        settings, nullptr, expected_revision);
}

extern "C" bool coffee_data_plane_pump_flow_configure_model(
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    uint32_t expected_revision) {
    return coffee_data_plane_pump_flow_configure_state(
        settings, model, nullptr, expected_revision);
}

extern "C" bool coffee_data_plane_pump_flow_configure_state(
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_learning_state_t *learning_state,
    uint32_t expected_revision) {
    if (!coffee_pump_calibration_valid(settings, model, learning_state)) return false;
    bool notify_worker = false;
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_drive_configure(&s_pump,
            expected_revision, settings, model, learning_state, &notify_worker);
    portEXIT_CRITICAL(&s_lock);
    if (notify_worker) pump_strength_notify_worker();
    return accepted;
}

extern "C" bool coffee_data_plane_pump_flow_shot_fit(const char *shot_id,
    uint32_t expected_revision, coffee_pump_flow_shot_fit_t *fit) {
    char id[COFFEE_SHOT_ID_BYTES] = {};
    if (!fit || !coffee_pump_strength_copy_id(id, shot_id)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool matches = coffee_drive_fit(&s_pump, id, expected_revision, fit);
    portEXIT_CRITICAL(&s_lock);
    return matches;
}

extern "C" bool coffee_data_plane_pump_flow_learning_commit(const char *shot_id,
    uint32_t expected_revision, const coffee_pump_flow_learning_state_t *learning) {
    char id[COFFEE_SHOT_ID_BYTES] = {};
    if (!learning || !coffee_pump_strength_copy_id(id, shot_id)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_drive_learn(&s_pump, id, expected_revision, learning);
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_steam_water_ready(void) {
    bool ready = false;
    portENTER_CRITICAL(&s_lock);
    if (pump_view(*coffee_drive_state(&s_pump)).steam_ready) {
        coffee_brew_input_t input = {};
        s_brew_observations.copy_brew_input_locked(&input);
        input.now_us = now_us();
        ready = coffee_brew_steam_input_safe(&input);
    }
    portEXIT_CRITICAL(&s_lock);
    return ready;
}

// Called after the brew owner has disarmed. Expire the old client's pending
// handoffs without erasing the recorder's observation of the physical shot.
extern "C" void coffee_data_plane_release_pump_control(void) {
    portENTER_CRITICAL(&s_lock);
    coffee_recipes_update(&s_recipes, COFFEE_BOOK_FINISH);
    const coffee_drive_request_t request = {};
    const bool notify = coffee_drive_command(&s_pump, COFFEE_DRIVE_RELEASE, &request);
    portEXIT_CRITICAL(&s_lock);
    if (notify) pump_strength_notify_worker();
}

extern "C" bool coffee_data_plane_brew_flush_override(bool active) {
    coffee_drive_request_t request = {};
    request.active = active;
    portENTER_CRITICAL(&s_lock);
    const bool notify_worker = coffee_drive_command(&s_pump, COFFEE_DRIVE_FLUSH, &request);
    const bool accepted = !active || notify_worker;
    portEXIT_CRITICAL(&s_lock);
    if (notify_worker) pump_strength_notify_worker();
    return accepted;
}

extern "C" bool coffee_data_plane_live_recipe(
    coffee_shot_recipe_t *recipe) {
    if (recipe == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    const bool available = s_recipes.status().live_valid &&
        !s_brew_observations.shot_idle_locked(s_status);
    if (available) *recipe = s_recipes.live().recipe;
    portEXIT_CRITICAL(&s_lock);
    return available;
}
