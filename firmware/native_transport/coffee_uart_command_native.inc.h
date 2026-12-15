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

typedef enum {
    COMMAND_ACCEPTED, COMMAND_INVALID, COMMAND_OFFLINE, COMMAND_OWNED,
    COMMAND_NO_WORKER, COMMAND_NO_RECEIPT,
} command_result_t;

static command_result_t enqueue_command_native(coffee_direction_t direction,
        const uint8_t *payload, size_t length, coffee_command_receipt_t *snapshot) {
    if (!coffee_validate_egress_bytes(direction, payload, length)) return COMMAND_INVALID;
    if (!generated_command_running()) return COMMAND_OFFLINE;
    if (direction == COFFEE_DIR_LCC_TO_GICAR) {
        bool startup_prime_active = false;
        if (coffee_uart.control_lock != NULL &&
            xSemaphoreTake(coffee_uart.control_lock,
                           portMAX_DELAY) == pdTRUE) {
            startup_prime_active = coffee_control_authority(&COFFEE_CONTROL_CORE).prime_active;
            xSemaphoreGive(coffee_uart.control_lock);
        }
        if (startup_prime_active) {
            coffee_uart_startup_prime_preempt();
            control_sync_owned_mask();
        }
    }
    const bool startup_cleanup_allowed =
        coffee_uart_startup_prime_generated_command_allowed(direction);
    coffee_generated_command_t command = {
        .direction = (uint8_t)direction, .length = (uint8_t)length,
        .queued_at_us = (uint64_t)esp_timer_get_time(),
    };
    memcpy(command.bytes, payload, length);
    const uint8_t bit = (uint8_t)(1U << direction);
    state_lock();
    QueueHandle_t queue = coffee_uart.command_queues[direction];
    if (!queue || !coffee_uart.worker_queue_sets[direction] || !coffee_uart.workers[direction] ||
        coffee_uart.published_lifecycle.state != COFFEE_STATE_RUNNING ||
        !coffee_uart.start_committed || coffee_uart.stop_requested ||
        coffee_uart.async_fault || !coffee_uart.runtime_id[0]) {
        state_unlock();
        return COMMAND_NO_WORKER;
    }
    if ((coffee_uart.control_claim_pending_mask & bit) ||
        ((coffee_uart.control_owned_mask & bit) && !startup_cleanup_allowed)) {
        state_unlock();
        return COMMAND_OWNED;
    }
    coffee_command_receipt_t *receipt = command_receipt_reserve_locked();
    if (!receipt) {
        state_unlock();
        return COMMAND_NO_RECEIPT;
    }
    command.run_generation = coffee_uart.run_generation;
    command.id = ++coffee_uart.next_command_id;
    if (!command.id) command.id = ++coffee_uart.next_command_id;
    *receipt = (coffee_command_receipt_t){
        .id = command.id, .requested = (uint16_t)length, .state = 1,
        .direction = (uint8_t)direction, .queued_at_us = command.queued_at_us,
    };
    if (coffee_generated_admission_reserve(&coffee_uart.generated_admission,
                                          direction, COFFEE_GENERATED_COMMAND_LIMIT)) {
        state_unlock();
        const bool sent = xQueueSend(queue, &command, 0) == pdTRUE;
        state_lock();
        coffee_generated_admission_submission_complete(
            &coffee_uart.generated_admission, direction, sent);
        if (!sent) {
            receipt->state = 4;
            receipt->error = COFFEE_ERR_BUSY;
        }
    } else {
        receipt->state = 4;
        receipt->error = COFFEE_ERR_BUSY;
    }
    *snapshot = *receipt;
    state_unlock();
    return COMMAND_ACCEPTED;
}
