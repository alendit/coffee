static int parse_and_validate_start(mp_obj_t lcc_object,
                                    mp_obj_t gicar_object,
                                    mp_obj_t profile_revision_object,
                                    mp_obj_t expected_revision_object,
                                    mp_obj_t runtime_id_object) {
    coffee_uart_config_t lcc = parse_port_config(lcc_object, 0);
    coffee_uart_config_t gicar = parse_port_config(gicar_object, 1);
    coffee_uart_config_t ports[COFFEE_TRANSPORT_PORTS] = {lcc, gicar};
    if (!coffee_validate_uart_pair(ports, COFFEE_SAFE_GPIO_MASK,
                                   COFFEE_MIN_BAUDRATE,
                                   COFFEE_MAX_BAUDRATE)) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART profile values conflict or are unavailable"));
    }

    copy_text_arg(coffee_uart.profile_revision,
                  sizeof(coffee_uart.profile_revision),
                  profile_revision_object, true);
    char expected_revision[65];
    copy_text_arg(expected_revision, sizeof(expected_revision),
                  expected_revision_object, true);
    if (strcmp(coffee_uart.profile_revision, expected_revision) != 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("hardware profile revision changed"));
    }
    if (!coffee_profile_revision_matches(coffee_uart.profile_revision,
                                         expected_revision)) {
        mp_raise_ValueError(MP_ERROR_TEXT("hardware profile revision is invalid"));
    }
    copy_text_arg(coffee_uart.runtime_id, sizeof(coffee_uart.runtime_id),
                  runtime_id_object, false);
    coffee_uart.ports[0] = lcc;
    coffee_uart.ports[1] = gicar;
    return 0;
}

static void reset_run_counters(void) {
    state_lock();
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
    if (coffee_uart.supervisor_start_done == NULL) {
        coffee_uart.supervisor_start_done = xSemaphoreCreateBinary();
    }
    if (coffee_uart.supervisor_done == NULL) {
        coffee_uart.supervisor_done = xSemaphoreCreateBinary();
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
        coffee_uart.supervisor_start_done != NULL &&
        coffee_uart.supervisor_done != NULL &&
        coffee_uart.control_lock != NULL &&
        coffee_uart.tx_locks[0] != NULL && coffee_uart.tx_locks[1] != NULL;
}

static bool ensure_control_core_storage(void) {
    if (coffee_uart.control_core != NULL) return true;
    // Core owns only bounded data arrays, not synchronization primitives.
    coffee_control_core_t *storage = (coffee_control_core_t *)heap_caps_calloc(
        1, sizeof(coffee_control_core_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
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

static bool reap_supervisor(uint32_t timeout_ms) {
    state_lock();
    bool active = coffee_uart.supervisor_active;
    bool pending = coffee_uart.supervisor_completion_pending;
    state_unlock();
    if (!pending) {
        return !active;
    }
    if (coffee_uart.supervisor_done == NULL ||
        xSemaphoreTake(coffee_uart.supervisor_done,
                       pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }
    vTaskDeleteWithCaps(coffee_uart.supervisor);
    state_lock();
    coffee_uart.supervisor = NULL;
    coffee_uart.supervisor_completion_pending = false;
    state_unlock();
    return true;
}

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

static mp_obj_t coffee_uart_start(size_t n_args, const mp_obj_t *args) {
    if (n_args != 5) {
        mp_raise_TypeError(MP_ERROR_TEXT("start expects two UART configs, profile revision, expected revision, and runtime id"));
    }

    if (!reap_supervisor(0)) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native transport cleanup owner is still active"));
    }
    coffee_lifecycle_t before = lifecycle_snapshot();
    if (before.state == COFFEE_STATE_RUNNING || before.reserved ||
        before.installed_mask != 0 || before.worker_mask != 0) {
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("native transport is already active or awaiting cleanup"));
    }
    parse_and_validate_start(args[0], args[1], args[2], args[3], args[4]);
    uart_capture_settings_load();
    flow_debug_capture_settings_load();
    if (uart_capture_enabled && !ensure_storage_record_ring()) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("native capture ring PSRAM allocation failed"));
    }
    coffee_data_plane_set_identity(coffee_uart.runtime_id,
                                   coffee_uart.profile_revision,
                                   COFFEE_FIRMWARE_REVISION,
                                   COFFEE_TRANSPORT_REVISION);
    if (!ensure_control_core_storage()) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("native control state PSRAM allocation failed"));
    }
    if (!coffee_data_plane_start()) {
        coffee_uart_raise_data_plane_start_error();
    }
    if (!ensure_supervisor_primitives()) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("native UART owner allocation failed"));
    }
    reset_run_counters();
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        coffee_control_core_init(&COFFEE_CONTROL_CORE);
        memset(&coffee_uart.control_ledger, 0,
               sizeof(coffee_uart.control_ledger));
        xSemaphoreGive(coffee_uart.control_lock);
    }
    state_lock();
    coffee_uart.control_owned_mask = 0;
    coffee_uart.startup_prime_monitor_mask = 0;
    /* A waiter from the previous stopped run still owns its barrier until it
     * observes the closed session and exits. Carry that reference into the
     * new run so it cannot decrement a newer waiter's count. */
    control_claim_pending_sync_mask_locked();
    coffee_uart.control_inflight_mask = 0;
    state_unlock();
    control_sync_owned_mask();
    (void)coffee_brew_runtime_start();
    state_lock();
    ++coffee_uart.run_generation;
    if (coffee_uart.run_generation == 0) ++coffee_uart.run_generation;
    state_unlock();
    while (xSemaphoreTake(coffee_uart.supervisor_start_done, 0) == pdTRUE) {
    }
    while (xSemaphoreTake(coffee_uart.supervisor_done, 0) == pdTRUE) {
    }
    xEventGroupClearBits(coffee_uart.control_events,
                         COFFEE_EVENT_WORKERS_START |
                         COFFEE_EVENT_WORKERS_STOP |
                         COFFEE_EVENT_OWNER_STOP |
                         COFFEE_EVENT_OWNER_FAULT);
    state_lock();
    if (coffee_uart.supervisor_active ||
        coffee_uart.supervisor_completion_pending) {
        state_unlock();
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native transport cleanup owner is still active"));
    }
    state_unlock();

    // This Python API still owns the interpreter lock; claim before spawning
    // the GIL-free supervisor, closing machine.UART's init-before-root window.
    if (coffee_reservation_preclaim(&coffee_uart.reservation,
                                   idf_claim_reservation, NULL) != COFFEE_OK) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("UART0/1 is in use or reserved"));
    }

    state_lock();
    if (coffee_uart.supervisor_active ||
        coffee_uart.supervisor_completion_pending) {
        state_unlock();
        coffee_reservation_release(&coffee_uart.reservation,
                                   idf_release_reservation, NULL);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native transport cleanup owner is still active"));
    }
    coffee_uart.supervisor_active = true;
    coffee_uart.supervisor_completion_pending = true;
    state_unlock();

    BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        native_supervisor, "coffee_uart_owner", COFFEE_SUPERVISOR_STACK_BYTES,
        NULL, ESP_TASKD_EVENT_PRIO, &coffee_uart.supervisor, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (created != pdPASS) {
        state_lock();
        coffee_uart.supervisor_active = false;
        coffee_uart.supervisor_completion_pending = false;
        state_unlock();
        coffee_reservation_release(&coffee_uart.reservation,
                                   idf_release_reservation, NULL);
        mp_raise_msg_varg(&mp_type_OSError,
                          MP_ERROR_TEXT("native UART owner task creation failed (%d)"),
                          (int)created);
    }

    return mp_const_none;
}
