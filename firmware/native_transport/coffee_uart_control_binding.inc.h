/* MicroPython adapters for the typed control service. Keep conversion and
 * Python object construction here; the native operations live in
 * coffee_uart_control_native.inc.h. */

static mp_uint_t control_integer(mp_obj_t object, mp_uint_t minimum,
                                mp_uint_t maximum, const char *message) {
    if (object == mp_const_true || object == mp_const_false)
        mp_raise_ValueError(MP_ERROR_TEXT("control values must be integers"));
    mp_int_t value = mp_obj_get_int(object);
    if (value < 0 || (mp_uint_t)value < minimum ||
        (mp_uint_t)value > maximum)
        mp_raise_ValueError(MP_ERROR_TEXT(message));
    return (mp_uint_t)value;
}

static coffee_direction_t control_direction_arg(mp_obj_t object) {
    char value[16];
    copy_text_arg(value, sizeof(value), object, false);
    if (strcmp(value, "lcc_to_gicar") == 0) return COFFEE_DIR_LCC_TO_GICAR;
    if (strcmp(value, "gicar_to_lcc") == 0) return COFFEE_DIR_GICAR_TO_LCC;
    mp_raise_ValueError(MP_ERROR_TEXT("invalid control direction"));
    return COFFEE_DIR_LCC_TO_GICAR;
}

static const char *control_receipt_state_name(uint8_t state) {
    switch (state) {
        case 1: return "pending";
        case 2: return "accepted";
        case 3: return "queued";
        case 4: return "started";
        case 5: return "completed";
        case 6: return "partial";
        case 8: return "closed";
        case 9: return "boundary_unavailable";
        case 7: return "failed";
        default: return "unknown";
    }
}

static const char *control_receipt_error_name(uint8_t error) {
    switch (error) {
        case 2: return "cancelled";
        case 3: return "boundary_unavailable";
        case 4: return "partial_tx";
        case 5: return "control_request_conflict";
        case 6: return "stale_control_request";
        case 1: return "control_mutation_rejected";
        default: return NULL;
    }
}

static mp_obj_t control_receipt_object(uint32_t request_id, const char *state,
                                       uint32_t generation, uint64_t expiry,
                                       const char *error) {
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_request_id, mp_obj_new_int_from_uint(request_id));
    dict_store(result, MP_QSTR_state, mp_obj_new_str(state, strlen(state)));
    dict_store(result, MP_QSTR_generation, mp_obj_new_int_from_uint(generation));
    dict_store(result, MP_QSTR_lease_expires_us, mp_obj_new_int_from_ull(expiry));
    dict_store(result, MP_QSTR_error, error == NULL ? mp_const_none :
        mp_obj_new_str(error, strlen(error)));
    return result;
}

static mp_obj_t control_request_receipt_object(
    const coffee_control_request_receipt_t *receipt) {
    mp_obj_t result = control_receipt_object(receipt->request_id,
        control_receipt_state_name(receipt->state), receipt->generation,
        receipt->lease_expires_us,
        control_receipt_error_name(receipt->error));
    dict_store(result, MP_QSTR_bytes_enqueued,
                     mp_obj_new_int(receipt->bytes_enqueued));
    dict_store(result, MP_QSTR_control_result,
                     mp_obj_new_int(receipt->control_result));
    dict_store(result, MP_QSTR_duplicate, mp_obj_new_bool(receipt->duplicate));
    dict_store(result, MP_QSTR_boundary_frame_id,
                     mp_obj_new_int_from_uint(receipt->boundary_frame_id));
    if (receipt->direction < COFFEE_TRANSPORT_PORTS) {
        const char *direction = receipt->direction == COFFEE_DIR_LCC_TO_GICAR ?
            "lcc_to_gicar" : "gicar_to_lcc";
        dict_store(result, MP_QSTR_direction, mp_obj_new_str(direction, 12));
    } else {
        dict_store(result, MP_QSTR_direction, mp_const_none);
    }
    return result;
}

static void control_raise_native_error(coffee_uart_control_native_error_t error) {
    switch (error) {
        case COFFEE_UART_CONTROL_NATIVE_INVALID_SESSION_ID:
            mp_raise_ValueError(MP_ERROR_TEXT("invalid control session_id"));
        case COFFEE_UART_CONTROL_NATIVE_NOT_RUNNING:
            mp_raise_msg(&mp_type_RuntimeError,
                         MP_ERROR_TEXT("control requires a running UART owner"));
        case COFFEE_UART_CONTROL_NATIVE_IDENTITY:
            mp_raise_ValueError(MP_ERROR_TEXT("stale or reused control identity"));
        case COFFEE_UART_CONTROL_NATIVE_OPEN_REJECTED:
            mp_raise_msg(&mp_type_RuntimeError,
                         MP_ERROR_TEXT("control session open rejected"));
        case COFFEE_UART_CONTROL_NATIVE_BUSY:
            mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("control owner is busy"));
        case COFFEE_UART_CONTROL_NATIVE_STALE_SESSION:
            mp_raise_ValueError(MP_ERROR_TEXT("control session identity is stale"));
        case COFFEE_UART_CONTROL_NATIVE_DIGEST:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("control request digest failed"));
        case COFFEE_UART_CONTROL_NATIVE_REQUEST:
            mp_raise_ValueError(MP_ERROR_TEXT(
                "control request_id conflicts or is older than the receipt watermark"));
        case COFFEE_UART_CONTROL_NATIVE_TX_LOCK:
            mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT(
                "control could not settle target TX"));
        case COFFEE_UART_CONTROL_NATIVE_UNSETTLED:
            mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT(
                "pending generated commands did not settle"));
        case COFFEE_UART_CONTROL_NATIVE_BARRIER:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("control claim barrier is unavailable"));
        case COFFEE_UART_CONTROL_NATIVE_BARRIER_LOST:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("control claim barrier was lost"));
        case COFFEE_UART_CONTROL_NATIVE_POLL_REJECTED:
            mp_raise_ValueError(MP_ERROR_TEXT("control poll rejected"));
        case COFFEE_UART_CONTROL_NATIVE_OK:
            return;
    }
}

/* This adapter owns the MicroPython thread transition; the service operation
 * owns the barrier and the settlement decision. */
static bool control_commands_settled_releasing_gil(uint8_t mask) {
    MP_THREAD_GIL_EXIT();
    const bool settled = control_commands_settled(mask);
    MP_THREAD_GIL_ENTER();
    return settled;
}

static void control_revoke_runtime_releasing_gil(const char *session_id) {
    MP_THREAD_GIL_EXIT();
    coffee_brew_runtime_revoke(session_id, "explicit_close",
                               "coffee_uart.control_close");
    MP_THREAD_GIL_ENTER();
}

static mp_obj_t coffee_uart_control_open(size_t n_args, const mp_obj_t *args) {
    if (n_args < 4 || n_args > 5) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_open expects session_id, runtime, profile revision, and lease_ms"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    char expected_runtime[COFFEE_CONTROL_RUNTIME_ID_BYTES];
    char expected_profile[COFFEE_CONTROL_PROFILE_REVISION_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    copy_text_arg(expected_runtime, sizeof(expected_runtime), args[1], false);
    copy_text_arg(expected_profile, sizeof(expected_profile), args[2], true);
    if (!control_session_id_valid(session_id))
        mp_raise_ValueError(MP_ERROR_TEXT("invalid control session_id"));
    const uint32_t lease_ms = control_integer(args[3],
        COFFEE_CONTROL_MIN_LEASE_MS, COFFEE_CONTROL_MAX_LEASE_MS,
        "control lease_ms is out of range");
    bool service_session = false;
    if (n_args == 5) {
        if (!mp_obj_is_bool(args[4])) {
            mp_raise_TypeError(MP_ERROR_TEXT(
                "control_open internal service role must be boolean"));
        }
        service_session = mp_obj_is_true(args[4]);
    }
    const coffee_uart_control_open_input_t input = {
        .session_id = session_id,
        .runtime_id = expected_runtime,
        .profile_revision = expected_profile,
        .lease_ms = lease_ms,
        .service_session = service_session,
    };
    coffee_uart_control_open_result_t opened = {0};
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_open_native(&input, &opened);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);

    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_session_id,
        mp_obj_new_str(session_id, strlen(session_id)));
    dict_store(result, MP_QSTR_runtime_id,
        mp_obj_new_str(expected_runtime, strlen(expected_runtime)));
    dict_store(result, MP_QSTR_profile_revision,
        mp_obj_new_str(expected_profile, strlen(expected_profile)));
    dict_store(result, MP_QSTR_run_generation,
        mp_obj_new_int_from_uint(opened.run_generation));
    dict_store(result, MP_QSTR_generation, mp_obj_new_int(0));
    dict_store(result, MP_QSTR_lease_ms, mp_obj_new_int_from_uint(lease_ms));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_open_obj, 4, 5,
                                           coffee_uart_control_open);

static mp_obj_t coffee_uart_control_publish(size_t n_args,
                                            const mp_obj_t *args) {
    if (n_args != 4) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_publish expects session_id, generation, request_id, and plan bytes"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    const uint32_t expected_generation = control_integer(args[1], 0, INT32_MAX,
        "control generation is out of range");
    const uint32_t request_id = control_integer(args[2], 1, INT32_MAX,
        "control request_id is out of range");
    if (!mp_obj_is_type(args[3], &mp_type_bytes))
        mp_raise_TypeError(MP_ERROR_TEXT("control plan must be bytes"));
    mp_obj_t payload_object = args[3];
    mp_buffer_info_t payload;
    mp_get_buffer_raise(payload_object, &payload, MP_BUFFER_READ);
    coffee_control_plan_t *plan = m_new(coffee_control_plan_t, 1);
    if (!coffee_control_decode_plan(payload.buf, payload.len, plan)) {
        m_del(coffee_control_plan_t, plan, 1);
        mp_raise_ValueError(MP_ERROR_TEXT("invalid bounded control plan"));
    }
    uint8_t fingerprint[32];
    const coffee_uart_control_native_error_t fingerprint_error =
        coffee_uart_control_publish_fingerprint(expected_generation,
            payload.buf, payload.len, fingerprint);
    if (fingerprint_error != COFFEE_UART_CONTROL_NATIVE_OK) {
        m_del(coffee_control_plan_t, plan, 1);
        control_raise_native_error(fingerprint_error);
    }
    coffee_control_request_receipt_t receipt = {0};
    MP_THREAD_GIL_EXIT();
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_publish_native(session_id, expected_generation,
            request_id, plan, fingerprint, &receipt);
    MP_THREAD_GIL_ENTER();
    m_del(coffee_control_plan_t, plan, 1);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);
    return control_request_receipt_object(&receipt);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_publish_obj, 4, 4,
                                           coffee_uart_control_publish);

static mp_obj_t coffee_uart_control_service(size_t n_args,
                                             const mp_obj_t *args) {
    if (n_args != 3) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_service expects session_id, request_id, and service bytes"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    const uint32_t request_id = control_integer(args[1], 1, INT32_MAX,
        "control request_id is out of range");
    if (!mp_obj_is_type(args[2], &mp_type_bytes))
        mp_raise_TypeError(MP_ERROR_TEXT("control service request must be bytes"));
    mp_obj_t payload_object = args[2];
    mp_buffer_info_t payload;
    mp_get_buffer_raise(payload_object, &payload, MP_BUFFER_READ);
    coffee_control_service_request_t *request =
        m_new(coffee_control_service_request_t, 1);
    if (!coffee_control_decode_service_request(payload.buf, payload.len,
                                                request)) {
        m_del(coffee_control_service_request_t, request, 1);
        mp_raise_ValueError(MP_ERROR_TEXT("invalid bounded service request"));
    }
    coffee_control_request_receipt_t receipt = {0};
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_service_native(session_id, request_id, request,
            payload.buf, payload.len, control_commands_settled_releasing_gil,
            &receipt);
    m_del(coffee_control_service_request_t, request, 1);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);
    return control_request_receipt_object(&receipt);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_service_obj, 3, 3,
                                           coffee_uart_control_service);

static mp_obj_t coffee_uart_control_inject(size_t n_args,
                                            const mp_obj_t *args) {
    if (n_args != 5) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_inject expects session_id, direction, frame, request_id, and deadline_ms"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    const coffee_direction_t direction = control_direction_arg(args[1]);
    mp_buffer_info_t frame;
    mp_get_buffer_raise(args[2], &frame, MP_BUFFER_READ);
    const uint32_t request_id = control_integer(args[3], 1, INT32_MAX,
        "control request_id is out of range");
    const uint32_t deadline_ms = control_integer(args[4],
        COFFEE_CONTROL_MIN_LEASE_MS, COFFEE_CONTROL_MAX_LEASE_MS,
        "injection deadline_ms is out of range");
    if (frame.len > COFFEE_CONTROL_MAX_FRAME_BYTES)
        mp_raise_ValueError(MP_ERROR_TEXT("injected frame exceeds native byte bound"));
    coffee_control_request_receipt_t receipt = {0};
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_inject_native(session_id, direction, frame.buf,
            frame.len, request_id, deadline_ms, &receipt);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);
    return control_request_receipt_object(&receipt);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_inject_obj, 5, 5,
                                           coffee_uart_control_inject);

static mp_obj_t coffee_uart_control_renew(size_t n_args,
                                           const mp_obj_t *args) {
    if (n_args != 3) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_renew expects session_id, request_id, and lease_ms"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    const uint32_t request_id = control_integer(args[1], 1, INT32_MAX,
        "control request_id is out of range");
    const uint32_t lease_ms = control_integer(args[2],
        COFFEE_CONTROL_MIN_LEASE_MS, COFFEE_CONTROL_MAX_LEASE_MS,
        "control lease_ms is out of range");
    coffee_control_request_receipt_t receipt = {0};
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_renew_native(session_id, request_id, lease_ms,
                                         &receipt);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);
    return control_request_receipt_object(&receipt);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_renew_obj, 3, 3,
                                           coffee_uart_control_renew);

static mp_obj_t coffee_uart_control_close(size_t n_args,
                                           const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_close expects session_id and request_id"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    const uint32_t request_id = control_integer(args[1], 1, INT32_MAX,
        "control request_id is out of range");
    coffee_control_request_receipt_t receipt = {0};
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_close_native(session_id, request_id,
            control_revoke_runtime_releasing_gil, &receipt);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);
    return control_request_receipt_object(&receipt);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_close_obj, 2, 2,
                                           coffee_uart_control_close);

static mp_obj_t coffee_uart_control_status(mp_obj_t session_object) {
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), session_object, false);
    coffee_uart_control_status_t status = {0};
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_status_native(session_id, &status);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);

    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_session_id,
        mp_obj_new_str(session_id, strlen(session_id)));
    dict_store(result, MP_QSTR_active,
        status.active ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_expired,
        status.expired ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_run_generation,
        mp_obj_new_int_from_uint(status.run_generation));
    dict_store(result, MP_QSTR_generation,
        mp_obj_new_int_from_uint(status.generation));
    dict_store(result, MP_QSTR_lease_expires_us,
        mp_obj_new_int_from_ull(status.lease_expires_us));
    dict_store(result, MP_QSTR_now_us, mp_obj_new_int_from_ull(status.now_us));
    dict_store(result, MP_QSTR_lease_expiry_service_delay_us,
        mp_obj_new_int_from_ull(status.lease_expiry_service_delay_us));
    dict_store(result, MP_QSTR_observation_lost,
        mp_obj_new_int_from_uint(status.observation_lost));
    const qstr direction_keys[] = {
        MP_QSTR_lcc_to_gicar, MP_QSTR_gicar_to_lcc,
    };
    mp_obj_t directions = mp_obj_new_dict(0);
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS; direction++) {
        const coffee_uart_control_direction_status_t *snapshot =
            &status.directions[direction];
        mp_obj_t item = mp_obj_new_dict(0);
        dict_store(item, MP_QSTR_enabled,
            snapshot->enabled ? mp_const_true : mp_const_false);
        dict_store(item, MP_QSTR_adopted_generation,
            mp_obj_new_int_from_uint(snapshot->adopted_generation));
        dict_store(item, MP_QSTR_malformed,
            mp_obj_new_int_from_uint(snapshot->malformed));
        dict_store(item, MP_QSTR_hold_expired,
            mp_obj_new_int_from_uint(snapshot->hold_expired));
        dict_store(item, MP_QSTR_matches,
            mp_obj_new_int_from_uint(snapshot->matches));
        dict_store(item, MP_QSTR_edits,
            mp_obj_new_int_from_uint(snapshot->edits));
        dict_store(item, MP_QSTR_drops,
            mp_obj_new_int_from_uint(snapshot->drops));
        dict_store(item, MP_QSTR_expiry_service_delay_us,
            mp_obj_new_int_from_ull(snapshot->expiry_service_delay_us));
        dict_store(item, MP_QSTR_injection_pending,
            snapshot->injection_pending ? mp_const_true : mp_const_false);
        dict_store(item, MP_QSTR_injection_state,
            mp_obj_new_int(snapshot->injection_state));
        dict_store(item, MP_QSTR_injection_request_id,
            mp_obj_new_int_from_uint(snapshot->injection_request_id));
        dict_store(item, MP_QSTR_injection_deadline_us,
            mp_obj_new_int_from_ull(snapshot->injection_deadline_us));
        dict_store(directions, direction_keys[direction], item);
    }
    dict_store(result, MP_QSTR_directions, directions);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_control_status_obj,
                                 coffee_uart_control_status);

static mp_obj_t coffee_uart_control_receipt(size_t n_args,
                                            const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_receipt expects session_id and request_id"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    const uint32_t request_id = control_integer(args[1], 1, INT32_MAX,
        "control request_id is out of range");
    coffee_control_request_receipt_t receipt = {0};
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_receipt_native(session_id, request_id, &receipt);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) control_raise_native_error(error);
    return control_request_receipt_object(&receipt);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_receipt_obj, 2, 2,
                                           coffee_uart_control_receipt);

static const char *control_action_name(uint8_t action) {
    switch (action) {
        case COFFEE_CONTROL_ACTION_PATCH: return "patch";
        case COFFEE_CONTROL_ACTION_REPLACE: return "replace";
        case COFFEE_CONTROL_ACTION_DROP: return "drop";
        default: return "pass";
    }
}

static mp_obj_t coffee_uart_control_poll(size_t n_args, const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "control_poll expects session_id and limit"));
    }
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    const uint8_t limit = (uint8_t)control_integer(args[1], 1,
        COFFEE_CONTROL_POLL_MAX, "control poll limit is out of range");
    coffee_control_poll_t *poll = coffee_uart_binding_scratch_alloc(sizeof(*poll));
    const coffee_uart_control_native_error_t error =
        coffee_uart_control_poll_native(session_id, limit, poll);
    if (error != COFFEE_UART_CONTROL_NATIVE_OK) {
        heap_caps_free(poll);
        control_raise_native_error(error);
    }
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t records = mp_obj_new_list(0, NULL);
        for (unsigned i = 0; i < poll->count; i++) {
            const coffee_control_observation_t *observation = &poll->records[i];
            mp_obj_t item = mp_obj_new_dict(0);
            dict_store(item, MP_QSTR_sequence,
                mp_obj_new_int_from_uint(observation->sequence));
            dict_store(item, MP_QSTR_frame_id,
                mp_obj_new_int_from_uint(observation->frame_id));
            dict_store(item, MP_QSTR_generation,
                mp_obj_new_int_from_uint(observation->generation));
            dict_store(item, MP_QSTR_rule_id,
                mp_obj_new_int_from_uint(observation->rule_id));
            const char *direction = observation->direction == COFFEE_DIR_LCC_TO_GICAR ?
                "lcc_to_gicar" : "gicar_to_lcc";
            const char *action = control_action_name(observation->action);
            dict_store(item, MP_QSTR_direction, mp_obj_new_str(direction, 12));
            dict_store(item, MP_QSTR_action, mp_obj_new_str(action, strlen(action)));
            dict_store(item, MP_QSTR_length, mp_obj_new_int(observation->length));
            dict_store(item, MP_QSTR_rx_us, mp_obj_new_int_from_ull(observation->rx_us));
            dict_store(item, MP_QSTR_original,
                mp_obj_new_bytes(observation->original, observation->length));
            mp_obj_list_append(records, item);
        }
        mp_obj_t result = mp_obj_new_dict(0);
        dict_store(result, MP_QSTR_records, records);
        dict_store(result, MP_QSTR_lost, mp_obj_new_int_from_uint(poll->lost));
        nlr_pop();
        heap_caps_free(poll);
        return result;
    }
    mp_obj_t exception = nlr.ret_val;
    heap_caps_free(poll);
    nlr_jump(exception);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_poll_obj, 2, 2,
                                           coffee_uart_control_poll);
