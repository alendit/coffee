// Called by the port with the GIL held before Python threads are deleted.
// No new bridge call can enter. Let finite native calls finish without needing
// to re-enter Python, then detach the client while the wire workers keep running.
void coffee_uart_native_soft_reset_cleanup(void) {
    TickType_t started = xTaskGetTickCount();
    while (__atomic_load_n(&binding_calls, __ATOMIC_ACQUIRE)) {
        if (xTaskGetTickCount() - started >= pdMS_TO_TICKS(COFFEE_OWNER_API_TIMEOUT_MS))
            esp_restart();
        vTaskDelay(1);
    }
    if (!coffee_machine_detach()) esp_restart();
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
