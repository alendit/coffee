#if ( configUSE_TRACE_FACILITY == 1 ) && \
    ( configGENERATE_RUN_TIME_STATS == 1 )
static bool coffee_profile_try_acquire(void) {
    bool acquired = false;
    portENTER_CRITICAL(&s_profile_guard);
    if (!s_profile_busy) {
        s_profile_busy = true;
        acquired = true;
    }
    portEXIT_CRITICAL(&s_profile_guard);
    return acquired;
}

static void coffee_profile_release(void) {
    portENTER_CRITICAL(&s_profile_guard);
    s_profile_busy = false;
    portEXIT_CRITICAL(&s_profile_guard);
}

static size_t coffee_profile_name_length(const char *name, size_t capacity) {
    size_t length = 0;
    while (length < capacity && name[length] != '\0') {
        ++length;
    }
    return length;
}

static const char *coffee_profile_state_name(eTaskState state) {
    switch (state) {
        case eRunning: return "running";
        case eReady: return "ready";
        case eBlocked: return "blocked";
        case eSuspended: return "suspended";
        case eDeleted: return "deleted";
        case eInvalid:
        default: return "invalid";
    }
}

static const char *coffee_profile_role_name(uint8_t role_id) {
    switch (role_id) {
        case COFFEE_PROFILE_ROLE_BREW_STORAGE: return "brew_storage";
        case COFFEE_PROFILE_ROLE_DISPLAY_UI: return "display_ui";
        case COFFEE_PROFILE_ROLE_WORKSPACE: return "workspace";
        case COFFEE_PROFILE_ROLE_CONTROL: return "control";
        default: return NULL;
    }
}

static mp_obj_t coffee_uart_profile_role(mp_obj_t role_object) {
    if (!mp_obj_is_str(role_object)) {
        mp_raise_TypeError(MP_ERROR_TEXT("profile_role expects a worker role"));
    }
    size_t role_length = 0;
    const char *role_name = mp_obj_str_get_data(role_object, &role_length);
    uint8_t role_id = 0;
    if (role_length == sizeof("brew_storage") - 1 &&
        memcmp(role_name, "brew_storage", role_length) == 0) {
        role_id = COFFEE_PROFILE_ROLE_BREW_STORAGE;
    } else if (role_length == sizeof("display_ui") - 1 &&
               memcmp(role_name, "display_ui", role_length) == 0) {
        role_id = COFFEE_PROFILE_ROLE_DISPLAY_UI;
    } else if (role_length == sizeof("workspace") - 1 &&
               memcmp(role_name, "workspace", role_length) == 0) {
        role_id = COFFEE_PROFILE_ROLE_WORKSPACE;
    } else if (role_length == sizeof("control") - 1 &&
               memcmp(role_name, "control", role_length) == 0) {
        role_id = COFFEE_PROFILE_ROLE_CONTROL;
    } else {
        mp_raise_ValueError(MP_ERROR_TEXT("unknown profile worker role"));
    }

    TaskStatus_t current_task = {0};
    vTaskGetInfo(NULL, &current_task, pdFALSE, eInvalid);
    portENTER_CRITICAL(&s_profile_guard);
    s_profile_roles[role_id - 1U].task_id = current_task.xTaskNumber;
    s_profile_roles[role_id - 1U].role_id = role_id;
    portEXIT_CRITICAL(&s_profile_guard);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_profile_role_obj,
                                 coffee_uart_profile_role);

static mp_obj_t coffee_uart_profile_busy_result(void) {
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_ok, mp_const_false);
    dict_store(result, MP_QSTR_busy, mp_const_true);
    return result;
}

static mp_obj_t coffee_uart_profile_snapshot(void) {
    if (!coffee_profile_try_acquire()) {
        return coffee_uart_profile_busy_result();
    }

    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t result = mp_obj_new_dict(0);
        if (s_profile_rows == NULL) {
            s_profile_rows = heap_caps_malloc(
                sizeof(*s_profile_rows) * COFFEE_PROFILE_TASK_CAPACITY,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (s_profile_rows == NULL) {
            dict_store(result, MP_QSTR_ok, mp_const_false);
            dict_store(result, MP_QSTR_busy, mp_const_false);
            dict_store(result, MP_QSTR_error,
                mp_obj_new_str("scratch_unavailable", 19));
            nlr_pop();
            coffee_profile_release();
            return result;
        }

        char runtime_id[65];
        state_lock();
        memcpy(runtime_id, coffee_uart.runtime_id, sizeof(runtime_id));
        state_unlock();
        runtime_id[sizeof(runtime_id) - 1] = '\0';

        UBaseType_t task_count = 0;
        UBaseType_t task_list_generation = 0;
        configRUN_TIME_COUNTER_TYPE sample_time = 0;
        BaseType_t counter_valid = pdFALSE;
        const uint64_t snapshot_started_us =
            (uint64_t)esp_timer_get_time();
        const BaseType_t snapshot_ok = xTaskGetSystemCpuSnapshot(
            s_profile_rows, COFFEE_PROFILE_TASK_CAPACITY, &task_count,
            &task_list_generation, &sample_time, &counter_valid);
        const uint64_t snapshot_finished_us =
            (uint64_t)esp_timer_get_time();

        dict_store(result, MP_QSTR_busy, mp_const_false);
        dict_store(result, MP_QSTR_runtime_id,
            mp_obj_new_str(runtime_id, strlen(runtime_id)));
        dict_store(result, MP_QSTR_capacity,
            mp_obj_new_int(COFFEE_PROFILE_TASK_CAPACITY));
        dict_store(result, MP_QSTR_task_list_generation,
            mp_obj_new_int_from_uint(task_list_generation));
        dict_store(result, MP_QSTR_task_list_generation_bits,
            mp_obj_new_int(8U * sizeof(UBaseType_t)));
        dict_store(result, MP_QSTR_task_id_bits,
            mp_obj_new_int(8U * sizeof(UBaseType_t)));
        dict_store(result, MP_QSTR_counter_bits,
            mp_obj_new_int(8U * sizeof(configRUN_TIME_COUNTER_TYPE)));
        dict_store(result, MP_QSTR_clock,
            mp_obj_new_str("esp_timer_since_boot_us", 23));
        dict_store(result, MP_QSTR_counter_hz, mp_obj_new_int(1000000));
        dict_store(result, MP_QSTR_core_count,
            mp_obj_new_int(configNUMBER_OF_CORES));
        dict_store(result, MP_QSTR_counter_valid,
            counter_valid == pdTRUE ? mp_const_true : mp_const_false);
        dict_store(result, MP_QSTR_snapshot_us,
            mp_obj_new_int_from_ull(snapshot_finished_us -
                                    snapshot_started_us));

        if (snapshot_ok != pdTRUE) {
            dict_store(result, MP_QSTR_ok, mp_const_false);
            dict_store(result, MP_QSTR_error,
                mp_obj_new_str("capacity_exceeded", 17));
            dict_store(result, MP_QSTR_required_task_count,
                mp_obj_new_int_from_uint(task_count));
            nlr_pop();
            coffee_profile_release();
            return result;
        }

        portENTER_CRITICAL(&s_profile_guard);
        for (UBaseType_t i = 0; i < task_count; ++i) {
            s_profile_role_by_row[i] = 0;
            for (size_t role = 0; role < COFFEE_PROFILE_ROLE_COUNT; ++role) {
                if (s_profile_roles[role].role_id != 0 &&
                    s_profile_roles[role].task_id ==
                        s_profile_rows[i].xTaskNumber) {
                    s_profile_role_by_row[i] = s_profile_roles[role].role_id;
                    break;
                }
            }
        }
        portEXIT_CRITICAL(&s_profile_guard);

        mp_obj_t tasks = mp_obj_new_list(0, NULL);
        for (UBaseType_t i = 0; i < task_count; ++i) {
            TaskCpuStatus_t *row = &s_profile_rows[i];
            const size_t name_length = coffee_profile_name_length(
                row->pcTaskName, sizeof(row->pcTaskName));
            const char *role_name =
                coffee_profile_role_name(s_profile_role_by_row[i]);
            mp_obj_t task = mp_obj_new_dict(0);
            dict_store(task, MP_QSTR_id,
                mp_obj_new_int_from_uint(row->xTaskNumber));
            dict_store(task, MP_QSTR_handle,
                mp_obj_new_int_from_uint((mp_uint_t)row->xHandle));
            dict_store(task, MP_QSTR_name,
                mp_obj_new_str(row->pcTaskName, name_length));
            dict_store(task, MP_QSTR_state,
                mp_obj_new_str(coffee_profile_state_name(row->eCurrentState),
                    strlen(coffee_profile_state_name(row->eCurrentState))));
            dict_store(task, MP_QSTR_priority,
                mp_obj_new_int_from_uint(row->uxCurrentPriority));
            dict_store(task, MP_QSTR_runtime_us,
                mp_obj_new_int_from_ull(
                    (unsigned long long)row->ulRunTimeCounter));
            dict_store(task, MP_QSTR_core,
                row->xRunningCore < 0 ? mp_const_none :
                mp_obj_new_int(row->xRunningCore));
            dict_store(task, MP_QSTR_role, role_name == NULL ? mp_const_none :
                mp_obj_new_str(role_name, strlen(role_name)));
            mp_obj_list_append(tasks, task);
        }
        dict_store(result, MP_QSTR_ok, mp_const_true);
        dict_store(result, MP_QSTR_task_count,
            mp_obj_new_int_from_uint(task_count));
        dict_store(result, MP_QSTR_sampled_at_us,
            mp_obj_new_int_from_ull((unsigned long long)sample_time));
        dict_store(result, MP_QSTR_tasks, tasks);
        const uint64_t native_total_us =
            (uint64_t)esp_timer_get_time() - snapshot_started_us;
        dict_store(result, MP_QSTR_native_total_us,
            mp_obj_new_int_from_ull(native_total_us));
        nlr_pop();
        coffee_profile_release();
        return result;
    }
    mp_obj_t exception = nlr.ret_val;
    coffee_profile_release();
    nlr_jump(exception);
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_profile_snapshot_obj,
                                 coffee_uart_profile_snapshot);
#else
static mp_obj_t coffee_uart_profile_role(mp_obj_t role_object) {
    (void)role_object;
    return mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_profile_role_obj,
                                 coffee_uart_profile_role);
static mp_obj_t coffee_uart_profile_snapshot(void) {
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_ok, mp_const_false);
    dict_store(result, MP_QSTR_error,
        mp_obj_new_str("runtime_stats_disabled", 22));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_profile_snapshot_obj,
                                 coffee_uart_profile_snapshot);
#endif

static bool coffee_uart_panic_copy_text(mp_obj_t value, char *destination,
                                        size_t capacity, size_t minimum,
                                        size_t maximum) {
    if (!mp_obj_is_str(value)) return false;
    size_t length = 0;
    const char *source = mp_obj_str_get_data(value, &length);
    if (length < minimum || length > maximum || length >= capacity) return false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char character = (unsigned char)source[index];
        if (character < 0x20U || character > 0x7EU) return false;
    }
    memcpy(destination, source, length);
    destination[length] = '\0';
    return true;
}

static mp_obj_t coffee_uart_panic_context(mp_obj_t release_object,
                                          mp_obj_t runtime_object,
                                          mp_obj_t version_object) {
    char release_id[65];
    char runtime_id[33];
    char firmware_version[24];
    if (!coffee_uart_panic_copy_text(release_object, release_id,
                                     sizeof(release_id), 64U, 64U) ||
        !coffee_uart_panic_copy_text(runtime_object, runtime_id,
                                     sizeof(runtime_id), 1U, 32U) ||
        !coffee_uart_panic_copy_text(version_object, firmware_version,
                                     sizeof(firmware_version), 1U, 23U) ||
        !coffee_panic_record_set_running(release_id, runtime_id,
                                         firmware_version)) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid panic record context"));
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(coffee_uart_panic_context_obj,
                                 coffee_uart_panic_context);

static mp_obj_t coffee_uart_panic_snapshot(void) {
    size_t size_bytes = 0;
    const uint8_t *snapshot = coffee_panic_record_snapshot(&size_bytes);
    return mp_obj_new_bytes((const byte *)snapshot, size_bytes);
}
