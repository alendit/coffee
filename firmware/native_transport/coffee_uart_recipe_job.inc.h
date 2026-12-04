static mp_obj_t coffee_uart_recipe_selected(void) {
    const size_t scratch_bytes = sizeof(coffee_shot_recipe_t) + 768;
    uint8_t *scratch = coffee_uart_binding_scratch_alloc(scratch_bytes);
    coffee_shot_recipe_t *recipe = (coffee_shot_recipe_t *)scratch;
    char *json = (char *)(scratch + sizeof(*recipe));
    if (!coffee_data_plane_selected_recipe(recipe)) {
        heap_caps_free(scratch);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("selected recipe snapshot is unavailable"));
    }
    size_t length = coffee_shot_json_recipe(recipe, json, 768);
    if (length == 0) {
        heap_caps_free(scratch);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("selected recipe snapshot exceeded its bound"));
    }
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t result = mp_obj_new_str(json, length);
        nlr_pop();
        heap_caps_free(scratch);
        return result;
    }
    mp_obj_t exception = nlr.ret_val;
    heap_caps_free(scratch);
    nlr_jump(exception);
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_recipe_selected_obj,
                                 coffee_uart_recipe_selected);

static mp_obj_t coffee_uart_shot_live_recipe(void) {
    const size_t scratch_bytes = sizeof(coffee_shot_recipe_t) + 768;
    uint8_t *scratch = coffee_uart_binding_scratch_alloc(scratch_bytes);
    coffee_shot_recipe_t *recipe = (coffee_shot_recipe_t *)scratch;
    char *json = (char *)(scratch + sizeof(*recipe));
    if (!coffee_data_plane_live_recipe(recipe)) {
        heap_caps_free(scratch);
        return mp_const_none;
    }
    size_t length = coffee_shot_json_recipe(recipe, json, 768);
    if (length == 0) {
        heap_caps_free(scratch);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("live shot recipe exceeded its bound"));
    }
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t result = mp_obj_new_str(json, length);
        nlr_pop();
        heap_caps_free(scratch);
        return result;
    }
    mp_obj_t exception = nlr.ret_val;
    heap_caps_free(scratch);
    nlr_jump(exception);
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_shot_live_recipe_obj,
                                 coffee_uart_shot_live_recipe);

static mp_obj_t coffee_uart_job(mp_obj_t id_object) {
    uint32_t job_id = (uint32_t)mp_obj_get_int(id_object);
    coffee_data_job_t *job = m_new0(coffee_data_job_t, 1);
    if (!coffee_data_plane_job(job_id, job)) {
        m_del(coffee_data_job_t, job, 1);
        mp_raise_msg(&mp_type_KeyError, MP_ERROR_TEXT("unknown job id"));
    }
    const char *kind = job->kind == 1 ? "configuration" :
        job->kind == 3 ? "ota_candidate_restore" :
        job->kind == 5 ? "recipe" :
        job->kind == 6 ? "shot" : "log_range";
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_id, mp_obj_new_int_from_uint(job->id));
    dict_store(result, MP_QSTR_kind, mp_obj_new_str(kind, strlen(kind)));
    dict_store(result, MP_QSTR_state,
        mp_obj_new_str(data_job_state_name(job->state),
                       strlen(data_job_state_name(job->state))));
    dict_store(result, MP_QSTR_eof, job->eof ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_length, mp_obj_new_int(job->length));
    dict_store(result, MP_QSTR_next_offset, mp_obj_new_int_from_uint(job->next_offset));
    dict_store(result, MP_QSTR_target_temperature_c,
        job->kind == 1 ? mp_obj_new_float((float)job->target_tenths / 10.0f) :
        mp_const_none);
    dict_store(result, MP_QSTR_filename, job->file_name[0] == '\0' ?
        mp_const_none : mp_obj_new_str(job->file_name, strlen(job->file_name)));
    const uint16_t inline_bytes = job->length <= sizeof(job->bytes) ?
        job->length : 0;
    dict_store(result, MP_QSTR_bytes,
               mp_obj_new_bytes(job->bytes, inline_bytes));
    if (job->kind == 6) {
        dict_store(result, MP_QSTR_storage_queue_us,
            mp_obj_new_int_from_uint(job->storage_queue_us));
        dict_store(result, MP_QSTR_sqlite_us,
            mp_obj_new_int_from_uint(job->sqlite_us));
        dict_store(result, MP_QSTR_c_json_us,
            mp_obj_new_int_from_uint(job->c_json_us));
        dict_store(result, MP_QSTR_payload_copy_us,
            mp_obj_new_int_from_uint(job->payload_copy_us));
    }
    dict_store(result, MP_QSTR_error, job->error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(job->error, strlen(job->error)));
    m_del(coffee_data_job_t, job, 1);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_job_obj, coffee_uart_job);

static mp_obj_t coffee_uart_job_payload(size_t n_args,
                                        const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "job_payload expects job id and offset"));
    }
    const uint32_t job_id = shot_uint32(args[0], 1, UINT32_MAX);
    const uint32_t offset = shot_uint32(args[1], 0, UINT32_MAX);
    coffee_data_job_t *scratch = m_new0(coffee_data_job_t, 1);
    uint16_t length = 0, total_length = 0;
    if (!coffee_data_plane_job_payload(job_id, offset, scratch->bytes,
            sizeof(scratch->bytes), &length, &total_length)) {
        m_del(coffee_data_job_t, scratch, 1);
        mp_raise_msg(&mp_type_KeyError, MP_ERROR_TEXT(
            "job payload is unavailable"));
    }
    (void)total_length;
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t result = mp_obj_new_bytes(scratch->bytes, length);
        nlr_pop();
        m_del(coffee_data_job_t, scratch, 1);
        return result;
    }
    mp_obj_t exception = nlr.ret_val;
    m_del(coffee_data_job_t, scratch, 1);
    nlr_jump(exception);
}
