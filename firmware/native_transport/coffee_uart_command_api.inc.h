static mp_obj_t coffee_uart_stop(void) {
    state_lock();
    bool active = coffee_uart.supervisor_active;
    state_unlock();
    if (active) {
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

static coffee_command_receipt_t *command_receipt_reserve_locked(void) {
    for (unsigned offset = 0; offset < COFFEE_COMMAND_RECEIPTS; offset++) {
        unsigned index = (coffee_uart.command_receipt_next + offset) %
            COFFEE_COMMAND_RECEIPTS;
        coffee_command_receipt_t *receipt =
            &coffee_uart.command_receipts[index];
        if (receipt->state != 1) {
            coffee_uart.command_receipt_next = (uint8_t)(
                (index + 1U) % COFFEE_COMMAND_RECEIPTS);
            return receipt;
        }
    }
    return NULL;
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
    if (!coffee_validate_egress_bytes(direction, payload.buf, payload.len)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "command payload must contain 1..64 bytes"));
    }
    if (!generated_command_running()) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native command port requires a running transport"));
    }
    if (direction == COFFEE_DIR_LCC_TO_GICAR) {
        bool startup_prime_active = false;
        if (coffee_uart.control_lock != NULL &&
            xSemaphoreTake(coffee_uart.control_lock,
                           portMAX_DELAY) == pdTRUE) {
            startup_prime_active = COFFEE_CONTROL_CORE.startup_prime.active;
            xSemaphoreGive(coffee_uart.control_lock);
        }
        if (startup_prime_active) {
            coffee_uart_startup_prime_preempt();
            control_sync_owned_mask();
        }
    }
    const bool startup_cleanup_allowed =
        coffee_uart_startup_prime_generated_command_allowed(direction);
    state_lock();
    const uint8_t direction_bit = (uint8_t)(1U << direction);
    const bool control_owns_target =
        (coffee_uart.control_owned_mask & direction_bit) != 0;
    const bool control_claim_pending =
        (coffee_uart.control_claim_pending_mask & direction_bit) != 0;
    state_unlock();
    if ((control_owns_target && !startup_cleanup_allowed) ||
        control_claim_pending) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("control_owns_target"));
    }

    coffee_generated_command_t command = {0};
    command.direction = (uint8_t)direction;
    command.length = (uint8_t)payload.len;
    memcpy(command.bytes, payload.buf, payload.len);
    command.queued_at_us = (uint64_t)esp_timer_get_time();
    QueueHandle_t command_queue = NULL;
    coffee_command_receipt_t *receipt = NULL;
    bool capacity_available = false;
    bool command_available = false;
    bool control_owns_target_now = false;
    bool control_claim_pending_now = false;
    state_lock();
    command_available = coffee_uart.published_lifecycle.state ==
            COFFEE_STATE_RUNNING && coffee_uart.start_committed &&
        !coffee_uart.stop_requested && coffee_uart.async_fault == 0 &&
        coffee_uart.command_queues[direction] != NULL &&
        coffee_uart.worker_queue_sets[direction] != NULL &&
        coffee_uart.workers[direction] != NULL;
    control_owns_target_now =
        (coffee_uart.control_owned_mask & direction_bit) != 0;
    control_claim_pending_now =
        (coffee_uart.control_claim_pending_mask & direction_bit) != 0;
    if (command_available && !control_claim_pending_now &&
        (!control_owns_target_now || startup_cleanup_allowed)) {
        receipt = command_receipt_reserve_locked();
    }
    if (receipt != NULL) {
        command.run_generation = coffee_uart.run_generation;
        command_queue = coffee_uart.command_queues[direction];
        uint32_t id = ++coffee_uart.next_command_id;
        if (id == 0) id = ++coffee_uart.next_command_id;
        command.id = id;
        memset(receipt, 0, sizeof(*receipt));
        receipt->id = id;
        receipt->requested = (uint16_t)payload.len;
        receipt->state = 1;
        receipt->direction = (uint8_t)direction;
        receipt->queued_at_us = command.queued_at_us;
        capacity_available = coffee_generated_admission_reserve(
            &coffee_uart.generated_admission, direction,
            COFFEE_GENERATED_COMMAND_LIMIT);
        if (!capacity_available) {
            receipt->state = 4;
            receipt->error = COFFEE_ERR_BUSY;
        }
    }
    uint32_t id = receipt == NULL ? 0 : receipt->id;
    state_unlock();
    if (!command_available) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("generated-command worker is unavailable"));
    }
    if ((control_owns_target_now && !startup_cleanup_allowed) ||
        control_claim_pending_now) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("control_owns_target"));
    }
    if (receipt == NULL) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("generated-command receipt ring is full"));
    }
    if (capacity_available && xQueueSend(command_queue, &command, 0) != pdTRUE) {
        state_lock();
        coffee_generated_admission_submission_complete(
            &coffee_uart.generated_admission, direction, false);
        for (unsigned i = 0; i < COFFEE_COMMAND_RECEIPTS; i++) {
            coffee_command_receipt_t *entry = &coffee_uart.command_receipts[i];
            if (entry->id == id) {
                entry->state = 4;
                entry->enqueued = 0;
                entry->error = COFFEE_ERR_BUSY;
                entry->queue_to_tx_fifo_valid = false;
                break;
            }
        }
        state_unlock();
    } else if (capacity_available) {
        state_lock();
        coffee_generated_admission_submission_complete(
            &coffee_uart.generated_admission, direction, true);
        state_unlock();
    }
    coffee_command_receipt_t snapshot = {0};
    state_lock();
    for (unsigned i = 0; i < COFFEE_COMMAND_RECEIPTS; i++) {
        if (coffee_uart.command_receipts[i].id == id) {
            snapshot = coffee_uart.command_receipts[i];
            break;
        }
    }
    state_unlock();
    return command_receipt_dict(&snapshot);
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
