static mp_obj_t coffee_uart_set_target(mp_obj_t value_object) {
    mp_float_t value = mp_obj_get_float(value_object);
    uint32_t job_id = coffee_data_plane_set_target((float)value);
    if (job_id == 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("target must be from 0 to 150 C"));
    }
    return mp_obj_new_int_from_uint(job_id);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_set_target_obj,
                                 coffee_uart_set_target);

static mp_obj_t coffee_uart_set_target_profile(mp_obj_t value_object) {
    mp_float_t value = mp_obj_get_float(value_object);
    if (!coffee_data_plane_set_target_profile((float)value)) {
        mp_raise_ValueError(MP_ERROR_TEXT("target must be from 0 to 150 C"));
    }
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_set_target_profile_obj,
                                 coffee_uart_set_target_profile);

static mp_obj_t coffee_uart_set_steam_target_profile(mp_obj_t value_object) {
    mp_float_t value = mp_obj_get_float(value_object);
    if (!coffee_data_plane_set_steam_target_profile((float)value)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "steam target must be from 0 to 150 C"));
    }
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_set_steam_target_profile_obj,
                                 coffee_uart_set_steam_target_profile);

// Binding calls can overlap across Python threads; keep scratch per-call and
// prefer PSRAM so large temporary copies do not consume native task stacks.
static void *coffee_uart_binding_scratch_alloc(size_t bytes) {
    void *scratch = heap_caps_calloc(1, bytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (scratch == NULL) {
        scratch = heap_caps_calloc(1, bytes,
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (scratch == NULL) {
        mp_raise_msg(&mp_type_MemoryError,
                     MP_ERROR_TEXT("native binding scratch allocation failed"));
    }
    return scratch;
}

static mp_obj_t coffee_uart_log_files(void) {
    coffee_log_file_t *files = coffee_uart_binding_scratch_alloc(
        sizeof(*files) * COFFEE_LOG_MAX_FILES);
    size_t count = coffee_data_plane_log_files(files, COFFEE_LOG_MAX_FILES);
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t result = mp_obj_new_list(0, NULL);
        for (size_t i = 0; i < count; ++i) {
            mp_obj_t file = mp_obj_new_dict(0);
            dict_store(file, MP_QSTR_name,
                mp_obj_new_str(files[i].name, strlen(files[i].name)));
            dict_store(file, MP_QSTR_size_bytes,
                mp_obj_new_int_from_ull(files[i].size_bytes));
            mp_obj_list_append(result, file);
        }
        nlr_pop();
        heap_caps_free(files);
        return result;
    }
    mp_obj_t exception = nlr.ret_val;
    heap_caps_free(files);
    nlr_jump(exception);
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_log_files_obj,
                                 coffee_uart_log_files);

static mp_obj_t coffee_uart_request_log_range(size_t n_args,
                                              const mp_obj_t *args) {
    if (n_args != 3) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "request_log_range expects filename, offset, and length"));
    }
    char name[COFFEE_LOG_NAME_BYTES];
    copy_text_arg(name, sizeof(name), args[0], false);
    mp_int_t offset = mp_obj_get_int(args[1]);
    mp_int_t length = mp_obj_get_int(args[2]);
    if (offset < 0 || length < 1 || length > COFFEE_LOG_PAGE_MAX) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid log range"));
    }
    uint32_t job_id = coffee_data_plane_request_log_range(
        name, (uint32_t)offset, (uint16_t)length);
    if (job_id == 0) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("log range is invalid or storage queue is full"));
    }
    return mp_obj_new_int_from_uint(job_id);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_request_log_range_obj,
    3, 3, coffee_uart_request_log_range);

static mp_obj_t coffee_uart_resource_history_submit(mp_obj_t line_object) {
    if (!mp_obj_is_str(line_object)) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "resource_history_submit expects one JSONL string"));
    }
    size_t length = 0;
    const char *line = mp_obj_str_get_data(line_object, &length);
    if (length == 0 || length > COFFEE_RESOURCE_LOG_LINE_MAX_BYTES ||
        line[length - 1] != '\n') {
        mp_raise_ValueError(MP_ERROR_TEXT("resource history row is outside bounds"));
    }
    if (!coffee_data_plane_resource_submit(line, length)) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("resource history queue is unavailable or full"));
    }
    return mp_const_true;
}
