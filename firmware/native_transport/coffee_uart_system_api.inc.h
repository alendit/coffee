void coffee_uart_native_soft_reset_cleanup(void) {
    coffee_uart_soft_reset_revoke_stop_input();
    state_lock();
    bool active = coffee_uart.supervisor_active;
    bool pending = coffee_uart.supervisor_completion_pending;
    state_unlock();
    if (active) {
        request_owner_stop();
    }
    if ((active || pending) &&
        !reap_supervisor(COFFEE_OWNER_API_TIMEOUT_MS)) {
        esp_restart();
    }
    coffee_lifecycle_t lifecycle = lifecycle_snapshot();
    if (lifecycle.reserved || lifecycle.installed_mask != 0 ||
        lifecycle.worker_mask != 0 ||
        coffee_uart.reservation.state != COFFEE_RESERVATION_NONE) {
        esp_restart();
    }
    char brew_session[COFFEE_CONTROL_SESSION_ID_BYTES] = {0};
    if (coffee_uart.control_lock != NULL &&
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        if (COFFEE_CONTROL_CORE.session.active)
            memcpy(brew_session, COFFEE_CONTROL_CORE.session.session_id,
                   sizeof(brew_session));
        xSemaphoreGive(coffee_uart.control_lock);
    }
    MP_THREAD_GIL_EXIT();
    if (brew_session[0] != '\0')
        coffee_brew_runtime_revoke(brew_session, "runtime_soft_reset",
                                 "coffee_uart.native_soft_reset_cleanup");
    coffee_brew_command_t unload = {0};
    coffee_brew_status_t brew_status;
    coffee_brew_runtime_status(&brew_status);
    if (brew_status.update_reserved && brew_status.update_token != 0) {
        coffee_data_plane_brew_asset_abort(brew_status.update_token);
        unload.kind = COFFEE_BREW_CMD_UPDATE_END;
    } else {
        unload.kind = COFFEE_BREW_CMD_UNLOAD;
    }
    coffee_brew_command_result_t brew_result = coffee_brew_runtime_command(
        &unload, COFFEE_BREW_COMMAND_WAIT_MS, &brew_status);
    MP_THREAD_GIL_ENTER();
    if (brew_result == COFFEE_BREW_RESULT_TIMEOUT ||
        brew_result == COFFEE_BREW_RESULT_BUSY ||
        (brew_result == COFFEE_BREW_RESULT_FAILED &&
         brew_status.update_reserved)) {
        esp_restart();
    }
    if (coffee_uart.control_core != NULL && coffee_uart.control_lock != NULL &&
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        coffee_control_core_init(&COFFEE_CONTROL_CORE);
        memset(&coffee_uart.control_ledger, 0,
               sizeof(coffee_uart.control_ledger));
        xSemaphoreGive(coffee_uart.control_lock);
    }
    coffee_lifecycle_init(&coffee_uart.lifecycle);
    state_lock();
    coffee_uart.published_lifecycle = coffee_uart.lifecycle;
    coffee_uart.stop_requested = true;
    coffee_uart.start_committed = false;
    coffee_uart.async_fault = 0;
    coffee_uart.profile_revision[0] = '\0';
    coffee_uart.runtime_id[0] = '\0';
    memset(coffee_uart.rx_bytes, 0, sizeof(coffee_uart.rx_bytes));
    memset(coffee_uart.tx_fifo_bytes, 0, sizeof(coffee_uart.tx_fifo_bytes));
    memset(coffee_uart.rx_to_tx_fifo, 0, sizeof(coffee_uart.rx_to_tx_fifo));
    coffee_uart.generated_command_count = 0;
    memset(coffee_uart.generated_bytes_requested, 0,
           sizeof(coffee_uart.generated_bytes_requested));
    memset(coffee_uart.generated_bytes_enqueued, 0,
           sizeof(coffee_uart.generated_bytes_enqueued));
    coffee_uart.target_write_lock_timeouts = 0;
    memset(coffee_uart.rx_buffer_discarded, 0,
           sizeof(coffee_uart.rx_buffer_discarded));
    coffee_uart.abandoned_bytes = 0;
    coffee_uart.read_errors = 0;
    coffee_uart.rx_overruns = 0;
    coffee_uart.framing_errors = 0;
    coffee_uart.parity_errors = 0;
    coffee_uart.worker_errors = 0;
    memset(&coffee_uart.generated_admission, 0,
           sizeof(coffee_uart.generated_admission));
    coffee_uart.supervisor_active = false;
    coffee_uart.supervisor_completion_pending = false;
    coffee_uart.control_owned_mask = 0;
    coffee_uart.startup_prime_monitor_mask = 0;
    memset(coffee_uart.control_claim_pending_waiters, 0,
           sizeof(coffee_uart.control_claim_pending_waiters));
    control_claim_pending_sync_mask_locked();
    coffee_uart.control_inflight_mask = 0;
    coffee_uart.control_last_session_id[0] = '\0';
    state_unlock();
    if (coffee_uart.control_events != NULL) {
        xEventGroupClearBits(coffee_uart.control_events,
                             COFFEE_EVENT_WORKERS_START |
                             COFFEE_EVENT_WORKERS_STOP |
                             COFFEE_EVENT_OWNER_STOP |
                             COFFEE_EVENT_OWNER_FAULT);
    }
    while (coffee_uart.supervisor_start_done != NULL &&
           xSemaphoreTake(coffee_uart.supervisor_start_done, 0) == pdTRUE) {
    }
    while (coffee_uart.supervisor_done != NULL &&
           xSemaphoreTake(coffee_uart.supervisor_done, 0) == pdTRUE) {
    }
}

static mp_obj_t coffee_uart_clock_sync_set_connected(mp_obj_t connected) {
    esp_err_t error = coffee_clock_sync_set_connected(mp_obj_is_true(connected));
    return MP_OBJ_NEW_SMALL_INT((mp_int_t)error);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_clock_sync_set_connected_obj,
                                 coffee_uart_clock_sync_set_connected);

static mp_obj_t coffee_uart_sound_configure(mp_obj_t volume_obj,
                                           mp_obj_t muted_obj) {
    if (!mp_obj_is_int(volume_obj) || mp_obj_is_bool(volume_obj) ||
        !mp_obj_is_bool(muted_obj)) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid sound settings"));
    }
    mp_int_t volume = mp_obj_get_int(volume_obj);
    if (volume < 0 || volume > 255) {
        mp_raise_ValueError(MP_ERROR_TEXT("sound volume must be 0 to 255"));
    }
    coffee_data_plane_sound_settings_set((uint8_t)volume,
                                         mp_obj_is_true(muted_obj));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_sound_configure_obj,
                                coffee_uart_sound_configure);

static mp_obj_t coffee_uart_display_sleep_configure(size_t n_args,
                                                   const mp_obj_t *args) {
    (void)n_args;
    mp_int_t enabled = mp_obj_get_int(args[0]);
    mp_int_t scheduled = mp_obj_get_int(args[1]);
    mp_int_t start = mp_obj_get_int(args[2]);
    mp_int_t end = mp_obj_get_int(args[3]);
    if ((enabled != 0 && enabled != 1) || (scheduled != 0 && scheduled != 1) ||
        start < 0 || start >= 1440 || end < 0 || end >= 1440 ||
        (enabled && scheduled && start == end)) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid display sleep settings"));
    }
    coffee_data_plane_display_sleep_settings_set(enabled, scheduled, start, end);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_display_sleep_configure_obj,
                                          4, 4, coffee_uart_display_sleep_configure);

static mp_obj_t coffee_uart_clock_sync_status(void) {
    return MP_OBJ_NEW_SMALL_INT((mp_int_t)coffee_clock_sync_status());
}
