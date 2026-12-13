static mp_obj_t coffee_uart_stop(void) {
    if (coffee_uart.supervisor && !stop_or_fault_requested()) {
        request_owner_stop();
    }
    return coffee_uart_status_dict();
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_stop_obj, coffee_uart_stop);

static const char *command_state_name(uint8_t state) {
    switch (state) {
        case 1: return "queued";
        case 2: return "completed";
        case 3: return "partial";
        case 4: return "failed";
        default: return "unknown";
    }
}

static mp_obj_t command_receipt_dict(const coffee_command_receipt_t *receipt) {
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_id, mp_obj_new_int_from_uint(receipt->id));
    dict_store(result, MP_QSTR_state,
               mp_obj_new_str(command_state_name(receipt->state),
                              strlen(command_state_name(receipt->state))));
    dict_store(result, MP_QSTR_direction,
               mp_obj_new_str(receipt->direction == COFFEE_DIR_LCC_TO_GICAR ?
                              "lcc_to_gicar" : "gicar_to_lcc",
                              receipt->direction == COFFEE_DIR_LCC_TO_GICAR ? 12 : 12));
    dict_store(result, MP_QSTR_bytes_requested,
               mp_obj_new_int(receipt->requested));
    dict_store(result, MP_QSTR_bytes_enqueued,
               mp_obj_new_int(receipt->enqueued));
    dict_store(result, MP_QSTR_error,
               mp_obj_new_str(error_name((coffee_error_t)receipt->error),
                              strlen(error_name((coffee_error_t)receipt->error))));
    dict_store(result, MP_QSTR_queue_to_tx_fifo_us,
        receipt->queue_to_tx_fifo_valid ?
            mp_obj_new_int_from_uint(receipt->queue_to_tx_fifo_us) :
            mp_const_none);
    return result;
}

static mp_obj_t coffee_uart_enqueue_command(size_t n_args,
                                             const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "enqueue_command expects direction and bytes payload"));
    }
    char direction_text[16];
    copy_text_arg(direction_text, sizeof(direction_text), args[0], false);
    coffee_direction_t direction;
    if (strcmp(direction_text, "lcc_to_gicar") == 0) {
        direction = COFFEE_DIR_LCC_TO_GICAR;
    } else if (strcmp(direction_text, "gicar_to_lcc") == 0) {
        direction = COFFEE_DIR_GICAR_TO_LCC;
    } else {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid generated command direction"));
    }
    if (!mp_obj_is_type(args[1], &mp_type_bytes)) {
        mp_raise_TypeError(MP_ERROR_TEXT("command payload must be bytes"));
    }
    mp_buffer_info_t payload;
    mp_get_buffer_raise(args[1], &payload, MP_BUFFER_READ);
    coffee_command_receipt_t snapshot;
    switch (enqueue_command_native(direction, payload.buf, payload.len, &snapshot)) {
        case COMMAND_ACCEPTED:
            return command_receipt_dict(&snapshot);
        case COMMAND_INVALID:
            mp_raise_ValueError(MP_ERROR_TEXT("command payload must contain 1..64 bytes"));
        case COMMAND_OFFLINE:
            mp_raise_msg(&mp_type_RuntimeError,
                MP_ERROR_TEXT("native command port requires a running transport"));
        case COMMAND_OWNED:
            mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("control_owns_target"));
        case COMMAND_NO_WORKER:
            mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("generated-command worker is unavailable"));
        default:
            mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("generated-command receipt ring is full"));
    }
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_enqueue_command_obj, 2, 2,
                                           coffee_uart_enqueue_command);

static mp_obj_t coffee_uart_command_status(mp_obj_t id_object) {
    uint32_t id = (uint32_t)mp_obj_get_int(id_object);
    coffee_command_receipt_t snapshot = {0};
    state_lock();
    for (unsigned i = 0; i < COFFEE_COMMAND_RECEIPTS; i++) {
        if (coffee_uart.command_receipts[i].id == id) {
            snapshot = coffee_uart.command_receipts[i];
            break;
        }
    }
    state_unlock();
    snapshot.id = id;
    return command_receipt_dict(&snapshot);
}
