extern "C" void coffee_brew_enter(coffee_brew_access_t *access) {
    portENTER_CRITICAL(&s_lock);
    access->owner = &s_pump;
    access->recipes = &s_recipes;
    access->live = &s_status.shot_live;
    access->observations = &s_brew_observations;
    access->runtime = s_runtime_id;
    access->high_water = &s_telemetry_high_water;
    access->dropped = &s_status.shot_admission_dropped;
}

extern "C" void coffee_brew_leave(void) { portEXIT_CRITICAL(&s_lock); }

extern "C" void coffee_brew_learning_ready_locked(void) {
    s_control_owner_wake_reasons |= COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING;
}

extern "C" void coffee_brew_trace(uint64_t at, const char *shot_id,
                                  const coffee_profile_trace_entry_t *entry) {
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    if (!queue) return;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_BREW_PROFILE;
    input.value.brew_profile.at_us = at;
    memcpy(input.value.brew_profile.shot_id, shot_id, sizeof(input.value.brew_profile.shot_id));
    input.value.brew_profile.entry = *entry;
    (void)xQueueSend(queue, &input, 0);
}

extern "C" void *coffee_capture_allocate(size_t bytes) {
    return heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void coffee_capture_free(void *pool) { heap_caps_free(pool); }

extern "C" void coffee_capture_operation(void) { storage_set_operation("flow-debug-store"); }

extern "C" void coffee_data_plane_brew_request_snapshot(
    coffee_brew_request_snapshot_t *request) {
    portENTER_CRITICAL(&s_lock);
    *request = s_recipes.status().request;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_data_plane_brew_runtime_snapshot(
    coffee_brew_runtime_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    memset(snapshot, 0, sizeof(*snapshot));
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.copy_runtime_projection_locked(s_status, snapshot);
    snapshot->machine_powered_at_us = s_machine_powered_at_us;
    memcpy(snapshot->runtime_id, s_runtime_id,
           sizeof(snapshot->runtime_id) - 1U);
    coffee_learning_read_locked(&snapshot->temperature_learning);
    coffee_recipes_project(&s_recipes, snapshot);
    coffee_pump_project(coffee_drive_state(&s_pump), snapshot);
    portEXIT_CRITICAL(&s_lock);
    return true;
}
