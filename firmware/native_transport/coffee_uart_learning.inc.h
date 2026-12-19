static mp_obj_t coffee_uart_stop_learning_update(size_t n_args,
                                                 const mp_obj_t *args) {
    if (n_args != 4) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "stop_learning_update expects profile, shot, target and yield"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_STOP_LEARNING_UPDATE;
    shot_copy_text(request.stop_learning.profile_key,
        sizeof(request.stop_learning.profile_key), args[0],
        "profile_key");
    shot_copy_text(request.stop_learning.shot_id,
        sizeof(request.stop_learning.shot_id), args[1], "shot_id");
    request.stop_learning.target_cg = (int32_t)shot_uint32(
        args[2], 1, 1000000U);
    request.stop_learning.final_yield_cg = (int32_t)shot_uint32(
        args[3], 0, 1000000U);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_stop_learning_update_obj, 4, 4,
    coffee_uart_stop_learning_update);

static mp_obj_t coffee_uart_stop_learning_reset(size_t n_args,
                                                 const mp_obj_t *args) {
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET;
    if (n_args == 1 && args[0] != mp_const_none) {
        shot_copy_text(request.stop_learning.profile_key,
            sizeof(request.stop_learning.profile_key), args[0],
            "profile_key");
    }
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_stop_learning_reset_obj,
                                 0, 1,
                                 coffee_uart_stop_learning_reset);

static mp_obj_t coffee_uart_stop_learning_status(void) {
    coffee_stop_learning_runtime_status_t status = {};
    if (!coffee_data_plane_stop_learning_status(&status)) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("stop learning status is unavailable"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_loaded, mp_obj_new_bool(status.loaded));
    dict_store(result, MP_QSTR_pending, mp_obj_new_bool(status.pending));
    dict_store(result, MP_QSTR_available, mp_obj_new_bool(status.available));
    dict_store(result, MP_QSTR_revision,
               mp_obj_new_int_from_uint(status.revision));
    dict_store(result, MP_QSTR_correction_cg,
               mp_obj_new_int(status.correction_cg));
    dict_store(result, MP_QSTR_profile_key,
        status.profile_key[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.profile_key, strlen(status.profile_key)));
    dict_store(result, MP_QSTR_last_trained_shot_id,
        status.last_trained_shot_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.last_trained_shot_id,
                       strlen(status.last_trained_shot_id)));
    dict_store(result, MP_QSTR_error,
        status.error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.error, strlen(status.error)));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_stop_learning_status_obj,
                                 coffee_uart_stop_learning_status);

static mp_obj_t coffee_uart_stop_learning_completion(mp_obj_t sequence_object) {
    const uint32_t expected_sequence = shot_uint32(
        sequence_object, 1, UINT32_MAX);
    coffee_shot_completed_summary_t summary = {};
    if (!coffee_data_plane_stop_learning_completion(expected_sequence,
                                                     &summary))
        return mp_const_none;
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_sequence,
               mp_obj_new_int_from_uint(summary.sequence));
    dict_store(result, MP_QSTR_shot_id,
        summary.shot_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(summary.shot_id, strlen(summary.shot_id)));
    dict_store(result, MP_QSTR_recipe_identity_hash,
               mp_obj_new_int_from_ull(summary.recipe_identity_hash));
    dict_store(result, MP_QSTR_recipe_revision,
               mp_obj_new_int_from_uint(summary.recipe_revision));
    dict_store(result, MP_QSTR_terminal_status,
               mp_obj_new_int(summary.terminal_status));
    dict_store(result, MP_QSTR_scale_tail_reason,
               mp_obj_new_int(summary.scale_tail_reason));
    dict_store(result, MP_QSTR_has_final_yield,
               mp_obj_new_bool(summary.has_final_yield));
    dict_store(result, MP_QSTR_final_yield_cg,
        summary.has_final_yield ? mp_obj_new_int(summary.final_yield_cg) :
        mp_const_none);
    dict_store(result, MP_QSTR_quality_flags,
               mp_obj_new_int_from_uint(summary.quality_flags));
    dict_store(result, MP_QSTR_scale_quality_flags,
               mp_obj_new_int_from_uint(summary.scale_quality_flags));
    dict_store(result, MP_QSTR_scale_generation,
               mp_obj_new_int_from_uint(summary.scale_generation));
    dict_store(result, MP_QSTR_scale_address_type,
               mp_obj_new_int(summary.scale_address_type));
    dict_store(result, MP_QSTR_scale_address,
               mp_obj_new_bytes(summary.scale_address,
                                sizeof(summary.scale_address)));
    dict_store(result, MP_QSTR_machine_end_us,
               mp_obj_new_int_from_ull(summary.machine_end_us));
    dict_store(result, MP_QSTR_tail_end_us,
               mp_obj_new_int_from_ull(summary.tail_end_us));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_stop_learning_completion_obj,
                                 coffee_uart_stop_learning_completion);

static mp_obj_t coffee_uart_temperature_learning_reset(
    size_t n_args, const mp_obj_t *args) {
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET;
    if (n_args == 1 && args[0] != mp_const_none) {
        shot_copy_text(request.payload.temperature_learning_profile_key,
            sizeof(request.payload.temperature_learning_profile_key), args[0],
            "profile_key");
    }
    const uint32_t job_id = coffee_data_plane_shot_submit(&request);
    if (job_id == 0) {
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("temperature learning reset was not queued"));
    }
    return mp_obj_new_int_from_uint(job_id);
}
