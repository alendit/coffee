static bool brew_pending_clear(uint8_t mask) {
    return control_claim_pending_end(mask);
}

static bool brew_pending_begin(uint8_t mask) {
    if (mask == 0 || !control_claim_pending_begin(mask)) return false;
    if (control_commands_settled(mask)) return true;
    (void)brew_pending_clear(mask);
    return false;
}

bool coffee_uart_brew_session_valid(const char *session_id) {
    if (session_id == NULL || coffee_uart.control_lock == NULL ||
        coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    uint64_t now = (uint64_t)esp_timer_get_time();
    bool valid = control_session_matches_locked(session_id) &&
        COFFEE_CONTROL_CORE.session.active &&
        now < COFFEE_CONTROL_CORE.session.lease_expires_us;
    xSemaphoreGive(coffee_uart.control_lock);
    return valid;
}

bool coffee_uart_brew_session_renew(const char *session_id, uint32_t epoch) {
    if (session_id == NULL || coffee_uart.control_lock == NULL ||
        coffee_uart.control_core == NULL ||
        epoch != coffee_brew_runtime_epoch() ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    uint64_t expiry = 0;
    coffee_control_result_t result =
        epoch == coffee_brew_runtime_epoch() &&
        control_session_matches_locked(session_id) ? coffee_control_renew(
            &COFFEE_CONTROL_CORE, session_id,
            (uint64_t)esp_timer_get_time(), 60000U, &expiry) :
            COFFEE_CONTROL_ERR_SESSION;
    xSemaphoreGive(coffee_uart.control_lock);
    return result == COFFEE_CONTROL_OK && epoch == coffee_brew_runtime_epoch();
}

static bool brew_claim_descriptor(coffee_control_descriptor_t *descriptor) {
    const coffee_builtin_frame_descriptor_t *builtin =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    if (descriptor == NULL || builtin == NULL) return false;
    memset(descriptor, 0, sizeof(*descriptor));
    descriptor->length = builtin->length;
    descriptor->header = builtin->header;
    descriptor->checksum_start = builtin->checksum_start;
    descriptor->checksum_end = builtin->checksum_end;
    descriptor->checksum_offset = builtin->checksum_offset;
    descriptor->checksum_mask = builtin->checksum_mask;
    descriptor->hold_us = builtin->hold_us;
    memcpy(descriptor->editable_mask, builtin->editable_mask,
           builtin->length);
    return coffee_control_validate_descriptor(descriptor);
}

static bool brew_gicar_claim_descriptor(
    coffee_control_descriptor_t *descriptor) {
    const coffee_builtin_frame_descriptor_t *builtin =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    if (descriptor == NULL || builtin == NULL) return false;
    memset(descriptor, 0, sizeof(*descriptor));
    descriptor->length = builtin->length;
    descriptor->header = builtin->header;
    descriptor->checksum_start = builtin->checksum_start;
    descriptor->checksum_end = builtin->checksum_end;
    descriptor->checksum_offset = builtin->checksum_offset;
    descriptor->checksum_mask = builtin->checksum_mask;
    descriptor->hold_us = builtin->hold_us;
    memcpy(descriptor->editable_mask, builtin->editable_mask,
           builtin->length);
    return coffee_control_validate_descriptor(descriptor);
}

static uint8_t brew_owner_mask_locked(const char *session_id,
                                      uint32_t owner_id);

static bool brew_output_program_locked(const char *session_id,
                                       uint32_t owner_id,
                                       uint8_t path_bits, uint64_t now_us) {
    coffee_control_program_step_t lcc_step = {0};
    lcc_step.duration_frames = 1U;
    lcc_step.values[2] = path_bits;
    return coffee_control_service_program(
        &COFFEE_CONTROL_CORE, session_id, owner_id,
        COFFEE_DIR_LCC_TO_GICAR, 0, false, true, 1, &lcc_step, now_us) ==
        COFFEE_CONTROL_OK;
}

static bool brew_button_suppress_locked(const char *session_id,
                                        uint32_t owner_id, uint64_t now_us) {
    coffee_control_program_step_t step = {0};
    step.duration_frames = 1U;
    return coffee_control_service_program(&COFFEE_CONTROL_CORE, session_id,
        owner_id, COFFEE_DIR_GICAR_TO_LCC, 0, false, true, 1, &step,
        now_us) == COFFEE_CONTROL_OK;
}

bool coffee_uart_brew_button_claim(const char *session_id, uint32_t epoch) {
    const uint8_t mask = (uint8_t)(1U << COFFEE_DIR_GICAR_TO_LCC);
    if (session_id == NULL || epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        !brew_pending_begin(mask)) return false;
    bool enabled[COFFEE_TRANSPORT_PORTS] = { false, false };
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {0};
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
        [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    enabled[COFFEE_DIR_GICAR_TO_LCC] = true;
    masks[COFFEE_DIR_GICAR_TO_LCC][1] = 0x08U;
    const bool descriptor_ok = brew_gicar_claim_descriptor(
        &descriptors[COFFEE_DIR_GICAR_TO_LCC]);
    coffee_control_result_t result = COFFEE_CONTROL_ERR_INVALID;
    if (descriptor_ok && xSemaphoreTake(coffee_uart.control_lock,
            portMAX_DELAY) == pdTRUE) {
        uint64_t now = (uint64_t)esp_timer_get_time();
        if (epoch == coffee_brew_runtime_epoch() &&
            control_session_matches_locked(session_id)) {
            result = coffee_control_service_claim(&COFFEE_CONTROL_CORE,
                session_id, COFFEE_BREW_BUTTON_OWNER_ID, enabled, descriptors,
                masks, now, 500U);
            if (result == COFFEE_CONTROL_OK &&
                !brew_button_suppress_locked(session_id,
                    COFFEE_BREW_BUTTON_OWNER_ID, now)) {
                (void)coffee_control_service_release(&COFFEE_CONTROL_CORE,
                    session_id, COFFEE_BREW_BUTTON_OWNER_ID, now);
                result = COFFEE_CONTROL_ERR_INVALID;
            }
        } else {
            result = COFFEE_CONTROL_ERR_SESSION;
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    const bool barrier_released = brew_pending_clear(mask);
    return barrier_released && result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

bool coffee_uart_brew_button_suppress(const char *session_id,
                                      uint32_t epoch) {
    if (session_id == NULL || epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const uint8_t mask = brew_owner_mask_locked(session_id,
        COFFEE_BREW_BUTTON_OWNER_ID);
    xSemaphoreGive(coffee_uart.control_lock);
    if (mask == 0 || !brew_pending_begin(mask)) return false;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_SESSION;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        uint64_t now = (uint64_t)esp_timer_get_time();
        if (epoch == coffee_brew_runtime_epoch() &&
            brew_owner_mask_locked(session_id,
                COFFEE_BREW_BUTTON_OWNER_ID) == mask &&
            control_session_matches_locked(session_id)) {
            result = brew_button_suppress_locked(session_id,
                COFFEE_BREW_BUTTON_OWNER_ID, now) ?
                COFFEE_CONTROL_OK : COFFEE_CONTROL_ERR_INVALID;
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    const bool barrier_released = brew_pending_clear(mask);
    return barrier_released && result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

bool coffee_uart_brew_button_renew(const char *session_id, uint32_t epoch) {
    if (session_id == NULL || epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    uint64_t expiry = 0;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_SESSION;
    if (epoch == coffee_brew_runtime_epoch() &&
        brew_owner_mask_locked(session_id, COFFEE_BREW_BUTTON_OWNER_ID) != 0) {
        result = coffee_control_service_renew(&COFFEE_CONTROL_CORE,
            session_id, COFFEE_BREW_BUTTON_OWNER_ID,
            (uint64_t)esp_timer_get_time(), 500U, &expiry);
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

void coffee_uart_brew_button_release(const char *session_id) {
    if (session_id == NULL || coffee_uart.control_lock == NULL ||
        coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return;
    uint8_t mask = brew_owner_mask_locked(session_id,
        COFFEE_BREW_BUTTON_OWNER_ID);
    xSemaphoreGive(coffee_uart.control_lock);
    if (mask == 0 || !brew_pending_begin(mask)) return;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        if (control_session_matches_locked(session_id) &&
            brew_owner_mask_locked(session_id, COFFEE_BREW_BUTTON_OWNER_ID) ==
                mask) {
            (void)coffee_control_service_release(&COFFEE_CONTROL_CORE,
                session_id, COFFEE_BREW_BUTTON_OWNER_ID,
                (uint64_t)esp_timer_get_time());
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    (void)brew_pending_clear(mask);
}

bool coffee_uart_brew_output_claim(const char *session_id, uint32_t epoch) {
    const uint8_t mask = (uint8_t)(1U << COFFEE_DIR_LCC_TO_GICAR);
    if (session_id == NULL || epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        !brew_pending_begin(mask)) return false;
    bool enabled[COFFEE_TRANSPORT_PORTS] = { false, false };
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {0};
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
        [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    enabled[COFFEE_DIR_LCC_TO_GICAR] = true;
    masks[COFFEE_DIR_LCC_TO_GICAR][2] = 0x30U;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_INVALID;
    if (brew_claim_descriptor(&descriptors[COFFEE_DIR_LCC_TO_GICAR]) &&
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        uint64_t now = (uint64_t)esp_timer_get_time();
        result = epoch == coffee_brew_runtime_epoch() &&
            control_session_matches_locked(session_id) ?
            coffee_control_service_claim(&COFFEE_CONTROL_CORE, session_id,
                COFFEE_BREW_OUTPUT_OWNER_ID, enabled, descriptors, masks,
                now, 500U) : COFFEE_CONTROL_ERR_SESSION;
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    const bool barrier_released = brew_pending_clear(mask);
    return barrier_released && result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

bool coffee_uart_brew_output_program(const char *session_id, uint32_t epoch,
                                     bool pump_on, bool valve_on) {
    if (session_id == NULL || epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const uint8_t mask = brew_owner_mask_locked(session_id,
        COFFEE_BREW_OUTPUT_OWNER_ID);
    xSemaphoreGive(coffee_uart.control_lock);
    if (mask != (uint8_t)(1U << COFFEE_DIR_LCC_TO_GICAR) ||
        !brew_pending_begin(mask)) return false;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_SESSION;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        uint64_t now = (uint64_t)esp_timer_get_time();
        if (epoch == coffee_brew_runtime_epoch() &&
            brew_owner_mask_locked(session_id,
                COFFEE_BREW_OUTPUT_OWNER_ID) == mask &&
            control_session_matches_locked(session_id)) {
            result = brew_output_program_locked(session_id,
                COFFEE_BREW_OUTPUT_OWNER_ID,
                (pump_on ? 0x10U : 0U) | (valve_on ? 0x20U : 0U), now) ?
                COFFEE_CONTROL_OK : COFFEE_CONTROL_ERR_INVALID;
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    const bool barrier_released = brew_pending_clear(mask);
    return barrier_released && result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

bool coffee_uart_brew_output_renew(const char *session_id, uint32_t epoch) {
    if (session_id == NULL || epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    uint64_t expiry = 0;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_SESSION;
    if (epoch == coffee_brew_runtime_epoch() &&
        brew_owner_mask_locked(session_id, COFFEE_BREW_OUTPUT_OWNER_ID) ==
            (uint8_t)(1U << COFFEE_DIR_LCC_TO_GICAR)) {
        result = coffee_control_service_renew(&COFFEE_CONTROL_CORE,
            session_id, COFFEE_BREW_OUTPUT_OWNER_ID,
            (uint64_t)esp_timer_get_time(), 500U, &expiry);
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

void coffee_uart_brew_output_release(const char *session_id) {
    if (session_id == NULL || coffee_uart.control_lock == NULL ||
        coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return;
    uint8_t mask = brew_owner_mask_locked(session_id,
        COFFEE_BREW_OUTPUT_OWNER_ID);
    xSemaphoreGive(coffee_uart.control_lock);
    if (mask == 0 || !brew_pending_begin(mask)) return;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        if (control_session_matches_locked(session_id) &&
            brew_owner_mask_locked(session_id, COFFEE_BREW_OUTPUT_OWNER_ID) ==
                mask) {
            (void)coffee_control_service_release(&COFFEE_CONTROL_CORE,
                session_id, COFFEE_BREW_OUTPUT_OWNER_ID,
                (uint64_t)esp_timer_get_time());
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    (void)brew_pending_clear(mask);
    coffee_data_plane_pump_strength_startup_notify();
}

bool coffee_uart_brew_cleaning_handoff(const char *session_id,
                                       uint32_t epoch) {
    const uint8_t mask = (uint8_t)(1U << COFFEE_DIR_GICAR_TO_LCC);
    if (session_id == NULL || epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        !brew_pending_begin(mask)) return false;
    coffee_control_descriptor_t descriptor = {0};
    bool descriptor_ok = brew_gicar_claim_descriptor(&descriptor);
    coffee_control_result_t result = COFFEE_CONTROL_ERR_INVALID;
    if (descriptor_ok && xSemaphoreTake(coffee_uart.control_lock,
            portMAX_DELAY) == pdTRUE) {
        uint64_t now = (uint64_t)esp_timer_get_time();
        if (epoch == coffee_brew_runtime_epoch() &&
            control_session_matches_locked(session_id) &&
            brew_owner_mask_locked(session_id,
                COFFEE_BREW_BUTTON_OWNER_ID) == mask &&
            brew_owner_mask_locked(session_id,
                COFFEE_BREW_OUTPUT_OWNER_ID) == 0) {
            result = coffee_control_service_cleaning_handoff(&COFFEE_CONTROL_CORE,
                session_id, &descriptor, now);
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    const bool barrier_released = brew_pending_clear(mask);
    return barrier_released && result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

bool coffee_uart_brew_claim(const char *session_id, uint32_t owner_id,
                            uint32_t epoch) {
    const uint8_t mask = (uint8_t)(1U << COFFEE_DIR_LCC_TO_GICAR);
    if (session_id == NULL || owner_id == 0 ||
        epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        !brew_pending_begin(mask)) return false;
    bool enabled[COFFEE_TRANSPORT_PORTS] = { false, false };
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {0};
    uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    enabled[COFFEE_DIR_LCC_TO_GICAR] = true;
    masks[COFFEE_DIR_LCC_TO_GICAR][2] = 0x08U;
    bool descriptor_ok = brew_claim_descriptor(
        &descriptors[COFFEE_DIR_LCC_TO_GICAR]);
    coffee_control_result_t result = COFFEE_CONTROL_ERR_INVALID;
    if (descriptor_ok &&
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        if (epoch == coffee_brew_runtime_epoch() &&
            control_session_matches_locked(session_id)) {
            result = coffee_control_service_claim(&COFFEE_CONTROL_CORE,
                session_id, owner_id, enabled, descriptors, masks,
                (uint64_t)esp_timer_get_time(), 500U);
        } else {
            result = COFFEE_CONTROL_ERR_SESSION;
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    bool barrier_released = brew_pending_clear(mask);
    return barrier_released && result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

static uint8_t brew_owner_mask_locked(const char *session_id, uint32_t owner_id) {
    if (!control_session_matches_locked(session_id)) return 0;
    for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; ++i) {
        const coffee_control_owner_t *owner = &COFFEE_CONTROL_CORE.owners[i];
        if (!owner->active || owner->owner_id != owner_id) continue;
        uint8_t mask = 0;
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             ++direction) {
            if (owner->enabled[direction]) mask |= (uint8_t)(1U << direction);
        }
        return mask;
    }
    return 0;
}

bool coffee_uart_brew_program(const char *session_id, uint32_t owner_id,
                              uint32_t epoch, uint64_t origin_us,
                              uint32_t period_us, uint32_t on_us) {
    if (session_id == NULL || owner_id == 0 ||
        epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    uint8_t mask = brew_owner_mask_locked(session_id, owner_id);
    xSemaphoreGive(coffee_uart.control_lock);
    if (mask == 0 || !brew_pending_begin(mask)) return false;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_SESSION;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        if (epoch == coffee_brew_runtime_epoch() &&
            brew_owner_mask_locked(session_id, owner_id) == mask) {
            result = coffee_control_service_program_window(
                &COFFEE_CONTROL_CORE, session_id, owner_id,
                COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, on_us,
                2U, 0x08U, (uint64_t)esp_timer_get_time());
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    bool barrier_released = brew_pending_clear(mask);
    return barrier_released && result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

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
    const bool owned = COFFEE_CONTROL_CORE.startup_prime.generation == generation &&
        (COFFEE_CONTROL_CORE.startup_prime.active ||
         COFFEE_CONTROL_CORE.startup_prime.safe_off_pending);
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
    const bool was_active = COFFEE_CONTROL_CORE.startup_prime.active ||
        COFFEE_CONTROL_CORE.startup_prime.safe_off_pending;
    coffee_control_startup_prime_preempt(&COFFEE_CONTROL_CORE);
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (was_active) coffee_data_plane_pump_strength_startup_notify();
}

void coffee_uart_startup_prime_cancel(void) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return;
    const bool was_active = COFFEE_CONTROL_CORE.startup_prime.active ||
        COFFEE_CONTROL_CORE.startup_prime.safe_off_pending;
    if (COFFEE_CONTROL_CORE.startup_prime.active) {
        (void)coffee_control_startup_prime_release(&COFFEE_CONTROL_CORE,
            COFFEE_CONTROL_CORE.startup_prime.generation,
            (uint64_t)esp_timer_get_time(), true);
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (was_active) coffee_data_plane_pump_strength_startup_notify();
}

bool coffee_uart_brew_renew(const char *session_id, uint32_t owner_id,
                            uint32_t epoch) {
    if (session_id == NULL || owner_id == 0 ||
        epoch != coffee_brew_runtime_epoch() ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    // Extending expiry changes no command, owner identity, mask, or program.
    // Serialize with revoke/expiry, but do not drain or fence UART commands.
    uint64_t expiry = 0;
    coffee_control_result_t result = COFFEE_CONTROL_ERR_SESSION;
    if (epoch == coffee_brew_runtime_epoch() &&
        brew_owner_mask_locked(session_id, owner_id) != 0) {
        result = coffee_control_service_renew(&COFFEE_CONTROL_CORE,
            session_id, owner_id, (uint64_t)esp_timer_get_time(),
            500U, &expiry);
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return result == COFFEE_CONTROL_OK &&
        epoch == coffee_brew_runtime_epoch();
}

void coffee_uart_brew_release(const char *session_id, uint32_t owner_id) {
    if (session_id == NULL || owner_id == 0 ||
        coffee_uart.control_lock == NULL || coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return;
    uint8_t mask = brew_owner_mask_locked(session_id, owner_id);
    xSemaphoreGive(coffee_uart.control_lock);
    if (mask == 0 || !brew_pending_begin(mask)) return;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        if (control_session_matches_locked(session_id) &&
            brew_owner_mask_locked(session_id, owner_id) == mask) {
            (void)coffee_control_service_release(&COFFEE_CONTROL_CORE,
                session_id, owner_id, (uint64_t)esp_timer_get_time());
        }
        control_sync_owned_mask_locked();
        xSemaphoreGive(coffee_uart.control_lock);
    }
    (void)brew_pending_clear(mask);
}
