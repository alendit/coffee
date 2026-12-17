// Platform operations for the Rust signal owner. Publish the detached
// ownership mask while the same mutex still excludes competing updates.
void *coffee_signal_take(void) {
    if (!coffee_uart.control_lock || !coffee_uart.control_core ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return NULL;
    return coffee_uart.control_core;
}

void coffee_signal_give(bool publish) {
    if (publish) control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
}

bool coffee_signal_begin(uint8_t mask) { return control_claim_pending_begin(mask); }
bool coffee_signal_settle(uint8_t mask) { return control_commands_settled(mask); }
bool coffee_signal_end(uint8_t mask) { return control_claim_pending_end(mask); }

bool coffee_uart_startup_prime_claim(uint32_t setup_timeout_us,
                                     uint32_t *generation_out) {
    if (generation_out == NULL || coffee_uart.control_lock == NULL ||
        !generated_command_running()) return false;
    *generation_out = 0;
    const uint8_t mask = (uint8_t)(1U << COFFEE_DIR_LCC_TO_GICAR);
    if (!control_claim_pending_begin(mask)) return false;
    bool settled = control_commands_settled(mask);
    bool tx_locked = false;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_BUSY;
    const unsigned tx_port = 1U;
    if (settled && coffee_uart.tx_locks[tx_port] != NULL &&
        xSemaphoreTake(coffee_uart.tx_locks[tx_port],
            pdMS_TO_TICKS(COFFEE_OWNER_API_TIMEOUT_MS)) == pdTRUE) {
        tx_locked = true;
        if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
            if (generated_command_running()) {
                result = coffee_control_startup_prime_claim(
                    &COFFEE_CONTROL_CORE, (uint64_t)esp_timer_get_time(),
                    setup_timeout_us, generation_out);
            }
            control_sync_owned_mask_locked();
            xSemaphoreGive(coffee_uart.control_lock);
        }
    }
    if (tx_locked) xSemaphoreGive(coffee_uart.tx_locks[tx_port]);
    const bool barrier_released = control_claim_pending_end(mask);
    return barrier_released && result == COFFEE_CONTROL_OK;
}

bool coffee_uart_startup_prime_start(uint32_t generation, uint32_t on_us) {
    if (generation == 0 || coffee_uart.control_lock == NULL ||
        !generated_command_running() ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const coffee_control_result_t result =
        coffee_control_startup_prime_start(&COFFEE_CONTROL_CORE, generation,
            (uint64_t)esp_timer_get_time(), on_us);
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return result == COFFEE_CONTROL_OK;
}

bool coffee_uart_startup_prime_current(uint32_t generation) {
    if (generation == 0 || coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const bool current = coffee_control_startup_prime_current(
        &COFFEE_CONTROL_CORE, generation,
        (uint64_t)esp_timer_get_time());
    xSemaphoreGive(coffee_uart.control_lock);
    return current;
}

bool coffee_uart_startup_prime_release(uint32_t generation,
                                       bool queue_safe_off) {
    if (generation == 0 || coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const coffee_control_authority_t auth = coffee_control_authority(&COFFEE_CONTROL_CORE);
    const bool owned = auth.prime_generation == generation && auth.prime_held;
    if (owned) {
        (void)coffee_control_startup_prime_release(&COFFEE_CONTROL_CORE,
            generation, (uint64_t)esp_timer_get_time(), queue_safe_off);
        control_sync_owned_mask_locked();
    }
    xSemaphoreGive(coffee_uart.control_lock);
    return owned;
}

void coffee_uart_startup_prime_preempt(void) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return;
    const bool was_active = coffee_control_authority(&COFFEE_CONTROL_CORE).prime_held;
    coffee_control_startup_prime_preempt(&COFFEE_CONTROL_CORE);
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (was_active) coffee_data_plane_pump_strength_startup_notify();
}

void coffee_uart_startup_prime_cancel(void) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return;
    const bool was_active = coffee_control_authority(&COFFEE_CONTROL_CORE).prime_held;
    coffee_control_startup_prime_preempt(&COFFEE_CONTROL_CORE);
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (was_active) coffee_data_plane_pump_strength_startup_notify();
}
