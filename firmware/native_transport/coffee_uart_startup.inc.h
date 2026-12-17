static void reset_run_counters(void) {
    xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY);
    coffee_control_core_init(&COFFEE_CONTROL_CORE);
    memset(&coffee_uart.control_ledger, 0, sizeof(coffee_uart.control_ledger));
    xSemaphoreGive(coffee_uart.control_lock);
    state_lock();
    if (++coffee_uart.run_generation == 0) ++coffee_uart.run_generation;
    coffee_uart.control_owned_mask = 0;
    coffee_uart.startup_prime_monitor_mask = 0;
    // A caller from the previous run may still own a pending claim.
    control_claim_pending_sync_mask_locked();
    coffee_uart.control_inflight_mask = 0;
    coffee_uart.stop_requested = false;
    coffee_uart.start_committed = false;
    coffee_uart.async_fault = 0;
    memset(coffee_uart.rx_bytes, 0, sizeof(coffee_uart.rx_bytes));
    memset(coffee_uart.tx_fifo_bytes, 0, sizeof(coffee_uart.tx_fifo_bytes));
    memset(coffee_uart.rx_to_tx_fifo, 0, sizeof(coffee_uart.rx_to_tx_fifo));
    coffee_uart.generated_command_count = 0;
    memset(coffee_uart.generated_bytes_requested, 0,
           sizeof(coffee_uart.generated_bytes_requested));
    memset(coffee_uart.generated_bytes_enqueued, 0,
           sizeof(coffee_uart.generated_bytes_enqueued));
    for (size_t i = 0; i < COFFEE_TRANSPORT_PORTS; ++i) {
        coffee_uart.worker_stack_min_free_bytes[i] = UINT32_MAX;
    }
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
    state_unlock();
}

static bool ensure_supervisor_primitives(void) {
    if (coffee_uart.control_events == NULL) {
        coffee_uart.control_events = xEventGroupCreate();
    }
    if (coffee_uart.control_lock == NULL) {
        coffee_uart.control_lock = xSemaphoreCreateMutex();
    }
    for (unsigned port = 0; port < COFFEE_TRANSPORT_PORTS; port++) {
        if (coffee_uart.tx_locks[port] == NULL) {
            coffee_uart.tx_locks[port] = xSemaphoreCreateMutex();
        }
    }
    return coffee_uart.control_events != NULL &&
        coffee_uart.control_lock != NULL &&
        coffee_uart.tx_locks[0] != NULL && coffee_uart.tx_locks[1] != NULL;
}

static bool ensure_control_core_storage(void) {
    if (coffee_uart.control_core != NULL) return true;
    // Core owns only bounded data arrays, not synchronization primitives.
    coffee_control_core_t *storage = (coffee_control_core_t *)heap_caps_calloc(
        1, coffee_control_core_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == NULL) return false;
    coffee_uart.control_core = storage;
    return true;
}

static bool ensure_storage_record_ring(void) {
    // The storage owner can keep draining this history across UART
    // stop/start; allocate once and retain it until the firmware restarts.
    capture_lock();
    bool available = coffee_uart.storage_records != NULL;
    capture_unlock();
    if (available) return true;

    coffee_capture_ring_t *candidate = (coffee_capture_ring_t *)heap_caps_calloc(
        1, sizeof(*candidate), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (candidate == NULL) return false;

    capture_lock();
    if (coffee_uart.storage_records == NULL) {
        coffee_uart.storage_records = candidate;
        candidate = NULL;
    }
    available = coffee_uart.storage_records != NULL;
    capture_unlock();

    // A concurrent start may have published its allocation first.
    if (candidate != NULL) heap_caps_free(candidate);
    return available;
}

// Called once, before the VM or any Python UART objects exist. Only the
// forwarding pair needs to be up independently of the application services.
void coffee_machine_boot(void) {
    if (!coffee_machine_profile_load(coffee_uart.ports, coffee_uart.profile_revision) ||
        !ensure_control_core_storage() || !ensure_supervisor_primitives()) return;
    uart_capture_settings_load();
    if (uart_capture_enabled && !ensure_storage_record_ring()) {
        uart_capture_enabled = false;
        uart_capture_settings_error = ESP_ERR_NO_MEM;
    }
    if (coffee_reservation_preclaim(&coffee_uart.reservation,
                                    idf_claim_reservation, NULL) != COFFEE_OK) return;
    if (xTaskCreatePinnedToCoreWithCaps(
            coffee_uart_supervisor_task, "coffee_uart_owner", COFFEE_SUPERVISOR_STACK_BYTES,
            NULL, ESP_TASKD_EVENT_PRIO, &coffee_uart.supervisor, tskNO_AFFINITY,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        coffee_uart.supervisor = NULL;
        coffee_reservation_release(&coffee_uart.reservation, idf_release_reservation, NULL);
    }
}

static bool coffee_uart_retry(const char *runtime_id, const char *profile_revision) {
    coffee_lifecycle_t state = lifecycle_snapshot();
    state_lock();
    const bool current = coffee_uart.supervisor &&
        (state.state == COFFEE_STATE_FAULT || state.state == COFFEE_STATE_STOPPED) &&
        coffee_client_matches(&coffee_uart.client, runtime_id) &&
        strcmp(coffee_uart.profile_revision, profile_revision) == 0;
    state_unlock();
    if (!current) return false;
    xTaskNotifyGive(coffee_uart.supervisor);
    return true;
}

static mp_obj_t coffee_uart_uart_capture_settings(size_t n_args,
                                                 const mp_obj_t *args) {
    uart_capture_settings_load();
    if (n_args != 0) {
        if (args[0] != mp_const_true && args[0] != mp_const_false)
            mp_raise_TypeError(MP_ERROR_TEXT("enabled must be boolean"));
        const bool enabled = args[0] == mp_const_true;
        if (enabled && !ensure_storage_record_ring())
            mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("capture ring allocation failed"));
        // Management only: persistence never holds the forwarding/capture lock.
        nvs_handle_t handle;
        esp_err_t result = nvs_open("coffee_capture", NVS_READWRITE, &handle);
        if (result == ESP_OK) {
            result = nvs_set_u8(handle, "enabled", enabled ? 1 : 0);
            if (result == ESP_OK) result = nvs_commit(handle);
            nvs_close(handle);
        }
        if (result != ESP_OK)
            mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("capture setting: %s"),
                              esp_err_to_name(result));
        capture_lock();
        uart_capture_enabled = enabled;
        if (!enabled && coffee_uart.storage_records != NULL) {
            // Discard queued raw logs; an already-started write may finish.
            coffee_uart.storage_records->head = 0;
            coffee_uart.storage_records->tail = 0;
            coffee_uart.storage_records->count = 0;
        }
        capture_unlock();
        uart_capture_settings_error = ESP_OK;
    }
    mp_obj_t result = mp_obj_new_dict(0);
    capture_lock();
    const bool enabled = uart_capture_enabled;
    capture_unlock();
    dict_store(result, MP_QSTR_enabled, enabled ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_error, uart_capture_settings_error == ESP_OK ?
        mp_const_none : mp_obj_new_str(esp_err_to_name(uart_capture_settings_error),
            strlen(esp_err_to_name(uart_capture_settings_error))));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_uart_capture_settings_obj,
                                          0, 1, coffee_uart_uart_capture_settings);

static mp_obj_t coffee_uart_flow_debug_capture_settings(size_t n_args,
                                                       const mp_obj_t *args) {
    flow_debug_capture_settings_load();
    if (n_args != 0) {
        if (args[0] != mp_const_true && args[0] != mp_const_false)
            mp_raise_TypeError(MP_ERROR_TEXT("enabled must be boolean"));
        const bool enabled = args[0] == mp_const_true;
        const bool previous = flow_debug_capture_enabled;
        if (!coffee_data_plane_flow_debug_capture_configure(enabled))
            mp_raise_msg(&mp_type_OSError,
                MP_ERROR_TEXT("flow debug PSRAM allocation failed"));
        nvs_handle_t handle;
        esp_err_t result = nvs_open(flow_debug_capture_namespace, NVS_READWRITE,
                                    &handle);
        if (result == ESP_OK) {
            result = nvs_set_u8(handle, "enabled", enabled ? 1 : 0);
            if (result == ESP_OK) result = nvs_commit(handle);
            nvs_close(handle);
        }
        if (result != ESP_OK) {
            (void)coffee_data_plane_flow_debug_capture_configure(previous);
            flow_debug_capture_settings_error = result;
            mp_raise_msg_varg(&mp_type_OSError,
                MP_ERROR_TEXT("flow debug setting: %s"),
                esp_err_to_name(result));
        }
        flow_debug_capture_enabled = enabled;
        flow_debug_capture_settings_error = ESP_OK;
    }
    coffee_pump_flow_debug_status_t status = {0};
    if (!coffee_data_plane_flow_debug_capture_status(&status))
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("flow debug status unavailable"));
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_enabled,
        status.enabled ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_active,
        status.active ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_active_shot_id,
        mp_obj_new_str(status.active_shot_id,
            strlen(status.active_shot_id)));
    dict_store(result, MP_QSTR_decision_capacity,
        mp_obj_new_int_from_uint(status.decision_capacity));
    dict_store(result, MP_QSTR_command_capacity,
        mp_obj_new_int_from_uint(status.command_capacity));
    dict_store(result, MP_QSTR_dropped_shots,
        mp_obj_new_int_from_uint(status.dropped_shots));
    dict_store(result, MP_QSTR_dropped_decisions,
        mp_obj_new_int_from_uint(status.dropped_decisions));
    dict_store(result, MP_QSTR_dropped_commands,
        mp_obj_new_int_from_uint(status.dropped_commands));
    dict_store(result, MP_QSTR_storage_errors,
        mp_obj_new_int_from_uint(status.storage_errors));
    dict_store(result, MP_QSTR_storage_error,
        status.error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.error, strlen(status.error)));
    const esp_err_t error = flow_debug_capture_settings_error;
    dict_store(result, MP_QSTR_error, error == ESP_OK ? mp_const_none :
        mp_obj_new_str(esp_err_to_name(error),
            strlen(esp_err_to_name(error))));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_flow_debug_capture_settings_obj, 0, 1,
    coffee_uart_flow_debug_capture_settings);

static void coffee_uart_raise_data_plane_start_error(void) {
    char detail[144] = {};
    coffee_data_plane_start_error(detail, sizeof(detail));
    if (detail[0] == '\0') {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("native data-plane worker allocation failed"));
        return;
    }
    mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s"), detail);
}

static mp_obj_t coffee_uart_start(mp_obj_t profile, mp_obj_t runtime) {
    char revision[65], runtime_id[65];
    copy_text_arg(revision, sizeof(revision), profile, true);
    copy_text_arg(runtime_id, sizeof(runtime_id), runtime, false);
    if (!coffee_uart_retry(runtime_id, revision))
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("UART retry unavailable for this runtime"));
    return mp_const_none;
}
