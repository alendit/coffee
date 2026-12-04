/* Typed UART control operations. MicroPython bindings own conversion and
 * result construction; these operations own identity, admission and ledger
 * transitions. Inputs that point into MicroPython bytes are consumed before
 * the binding returns and are never retained by the native owner. */

typedef enum {
    COFFEE_UART_CONTROL_NATIVE_OK = 0,
    COFFEE_UART_CONTROL_NATIVE_INVALID_SESSION_ID,
    COFFEE_UART_CONTROL_NATIVE_NOT_RUNNING,
    COFFEE_UART_CONTROL_NATIVE_IDENTITY,
    COFFEE_UART_CONTROL_NATIVE_OPEN_REJECTED,
    COFFEE_UART_CONTROL_NATIVE_BUSY,
    COFFEE_UART_CONTROL_NATIVE_STALE_SESSION,
    COFFEE_UART_CONTROL_NATIVE_DIGEST,
    COFFEE_UART_CONTROL_NATIVE_REQUEST,
    COFFEE_UART_CONTROL_NATIVE_TX_LOCK,
    COFFEE_UART_CONTROL_NATIVE_UNSETTLED,
    COFFEE_UART_CONTROL_NATIVE_BARRIER,
    COFFEE_UART_CONTROL_NATIVE_BARRIER_LOST,
    COFFEE_UART_CONTROL_NATIVE_POLL_REJECTED,
} coffee_uart_control_native_error_t;

typedef bool (*coffee_uart_control_settled_fn)(uint8_t mask);
typedef void (*coffee_uart_control_revoke_fn)(const char *session_id);

typedef struct {
    const char *session_id;
    const char *runtime_id;
    const char *profile_revision;
    uint32_t lease_ms;
    bool service_session;
} coffee_uart_control_open_input_t;

typedef struct {
    uint32_t run_generation;
} coffee_uart_control_open_result_t;

typedef struct {
    uint8_t enabled;
    uint32_t adopted_generation;
    uint32_t malformed;
    uint32_t hold_expired;
    uint32_t matches;
    uint32_t edits;
    uint32_t drops;
    uint64_t expiry_service_delay_us;
    bool injection_pending;
    uint8_t injection_state;
    uint32_t injection_request_id;
    uint64_t injection_deadline_us;
} coffee_uart_control_direction_status_t;

typedef struct {
    bool active;
    bool expired;
    uint32_t run_generation;
    uint32_t generation;
    uint32_t observation_lost;
    uint64_t lease_expires_us;
    uint64_t now_us;
    uint64_t lease_expiry_service_delay_us;
    coffee_uart_control_direction_status_t directions[COFFEE_TRANSPORT_PORTS];
} coffee_uart_control_status_t;

static bool control_session_id_valid(const char *value) {
    size_t length = strlen(value);
    if (length == 0 || length >= COFFEE_CONTROL_SESSION_ID_BYTES) return false;
    for (size_t i = 0; i < length; i++) {
        char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') || c == '_' || c == '-' || c == ':')) {
            return false;
        }
    }
    return true;
}

/* Called with control_lock held. Session identity always precedes ledger
 * access so a stale caller cannot inspect request watermarks. */
static bool control_session_matches_locked(const char *session_id) {
    return session_id != NULL &&
        COFFEE_CONTROL_CORE.session.session_id[0] != '\0' &&
        strcmp(session_id, COFFEE_CONTROL_CORE.session.session_id) == 0;
}

static void control_encode_u32(uint8_t output[4], uint32_t value) {
    output[0] = (uint8_t)value;
    output[1] = (uint8_t)(value >> 8);
    output[2] = (uint8_t)(value >> 16);
    output[3] = (uint8_t)(value >> 24);
}

static bool control_request_fingerprint(uint8_t operation,
                                        const uint8_t *metadata,
                                        size_t metadata_length,
                                        const uint8_t *payload,
                                        size_t payload_length,
                                        uint8_t fingerprint[32]) {
    uint8_t prefix[9] = {operation};
    control_encode_u32(prefix + 1, (uint32_t)metadata_length);
    control_encode_u32(prefix + 5, (uint32_t)payload_length);
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool ok = mbedtls_sha256_starts(&context, 0) == 0 &&
        mbedtls_sha256_update(&context, prefix, sizeof(prefix)) == 0;
    if (ok && metadata_length != 0) {
        ok = metadata != NULL && mbedtls_sha256_update(&context, metadata,
                                                       metadata_length) == 0;
    }
    if (ok && payload_length != 0) {
        ok = payload != NULL && mbedtls_sha256_update(&context, payload,
                                                      payload_length) == 0;
    }
    if (ok) ok = mbedtls_sha256_finish(&context, fingerprint) == 0;
    mbedtls_sha256_free(&context);
    return ok;
}

/* Caller holds control_lock after validating the stored owner identity. */
static coffee_control_request_result_t control_receipt_begin(
    const char *session_id, uint32_t request_id, uint8_t operation,
    const uint8_t fingerprint[32],
    coffee_control_request_receipt_t **receipt) {
    return coffee_control_request_begin(&coffee_uart.control_ledger,
        session_id, operation, request_id, fingerprint, receipt);
}

static coffee_control_request_receipt_t *control_receipt_find(
    const char *session_id, uint32_t request_id) {
    return coffee_control_request_find(&coffee_uart.control_ledger,
                                       session_id, request_id);
}

/* Called with control_lock held after core injection state changes. */
static void control_sync_injection_receipt(unsigned direction) {
    coffee_control_injection_t *injection =
        &COFFEE_CONTROL_CORE.injections[direction];
    if (injection->request_id == 0) return;
    coffee_control_request_receipt_t *receipt = control_receipt_find(
        COFFEE_CONTROL_CORE.session.session_id, injection->request_id);
    if (receipt == NULL) return;
    receipt->direction = (uint8_t)direction;
    receipt->boundary_frame_id = injection->boundary_frame_id;
    receipt->bytes_enqueued = injection->enqueued;
    if (injection->state == 1) {
        receipt->state = 3;
    } else if (injection->state == 2) {
        receipt->state = 4;
    } else if (injection->state == 3) {
        receipt->state = 5;
        receipt->error = 0;
    } else if (injection->state == 4) {
        receipt->state = injection->error == 3 ? 9 :
            injection->error == 4 && injection->enqueued != 0 ? 6 : 7;
        receipt->error = injection->error == 3 ? 3 :
            injection->error == 2 ? 2 :
            injection->error == 4 ? 4 : 1;
    }
}

static coffee_uart_control_native_error_t coffee_uart_control_open_native(
    const coffee_uart_control_open_input_t *input,
    coffee_uart_control_open_result_t *result) {
    if (!control_session_id_valid(input->session_id))
        return COFFEE_UART_CONTROL_NATIVE_INVALID_SESSION_ID;

    coffee_lifecycle_t lifecycle = lifecycle_snapshot();
    state_lock();
    bool identity_matches =
        strcmp(input->runtime_id, coffee_uart.runtime_id) == 0 &&
        strcmp(input->profile_revision, coffee_uart.profile_revision) == 0;
    uint32_t run_generation = coffee_uart.run_generation;
    bool reused = strcmp(input->session_id,
                         coffee_uart.control_last_session_id) == 0;
    state_unlock();
    if (lifecycle.state != COFFEE_STATE_RUNNING || !generated_command_running())
        return COFFEE_UART_CONTROL_NATIVE_NOT_RUNNING;
    if (!identity_matches || reused) return COFFEE_UART_CONTROL_NATIVE_IDENTITY;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;

    const bool startup_prime_was_active =
        COFFEE_CONTROL_CORE.startup_prime.active ||
        COFFEE_CONTROL_CORE.startup_prime.safe_off_pending;
    coffee_control_result_t status = coffee_control_open_with_role(
        &COFFEE_CONTROL_CORE, input->session_id, input->runtime_id,
        input->profile_revision, run_generation,
        (uint64_t)esp_timer_get_time(), input->lease_ms,
        input->service_session);
    if (status == COFFEE_CONTROL_OK && !coffee_control_request_ledger_reset(
            &coffee_uart.control_ledger, input->session_id)) {
        coffee_control_close(&COFFEE_CONTROL_CORE, input->session_id);
        status = COFFEE_CONTROL_ERR_INVALID;
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (status != COFFEE_CONTROL_OK)
        return COFFEE_UART_CONTROL_NATIVE_OPEN_REJECTED;
    if (startup_prime_was_active)
        coffee_data_plane_pump_strength_startup_notify();
    state_lock();
    memcpy(coffee_uart.control_last_session_id, input->session_id,
           strlen(input->session_id) + 1U);
    state_unlock();
    result->run_generation = run_generation;
    return COFFEE_UART_CONTROL_NATIVE_OK;
}

static bool generated_commands_settled_locked(uint8_t mask) {
    if ((coffee_uart.control_inflight_mask & mask) != 0) return false;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if ((mask & (1U << direction)) != 0 &&
            coffee_uart.generated_admission.pending_by_direction[direction] != 0) {
            return false;
        }
    }
    return true;
}

static void control_claim_pending_sync_mask_locked(void) {
    uint8_t mask = 0;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (coffee_uart.control_claim_pending_waiters[direction] != 0)
            mask |= (uint8_t)(1U << direction);
    }
    coffee_uart.control_claim_pending_mask = mask;
}

/* The reference count keeps admission closed across overlapping Python and
 * native-brew claims until each owner completes its own handoff. */
static bool control_claim_pending_begin(uint8_t mask) {
    state_lock();
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if ((mask & (1U << direction)) != 0 &&
            coffee_uart.control_claim_pending_waiters[direction] == UINT8_MAX) {
            state_unlock();
            return false;
        }
    }
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if ((mask & (1U << direction)) == 0) continue;
        coffee_uart.control_claim_pending_waiters[direction]++;
    }
    control_claim_pending_sync_mask_locked();
    state_unlock();
    return true;
}

static bool control_claim_pending_end(uint8_t mask) {
    state_lock();
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if ((mask & (1U << direction)) != 0 &&
            coffee_uart.control_claim_pending_waiters[direction] == 0) {
            state_unlock();
            return false;
        }
    }
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if ((mask & (1U << direction)) == 0) continue;
        coffee_uart.control_claim_pending_waiters[direction]--;
    }
    control_claim_pending_sync_mask_locked();
    state_unlock();
    return true;
}

/* Heap-free wait. The binding releases the GIL for the complete operation. */
static bool control_commands_settled(uint8_t mask) {
    for (unsigned attempt = 0; attempt < 800; attempt++) {
        state_lock();
        bool settled = generated_commands_settled_locked(mask);
        state_unlock();
        if (settled) return true;
        vTaskDelay(1);
    }
    return false;
}

static coffee_uart_control_native_error_t coffee_uart_control_publish_fingerprint(
    uint32_t expected_generation, const uint8_t *payload,
    size_t payload_length, uint8_t fingerprint[32]) {
    uint8_t metadata[4];
    control_encode_u32(metadata, expected_generation);
    return control_request_fingerprint(1, metadata, sizeof(metadata), payload,
        payload_length, fingerprint) ? COFFEE_UART_CONTROL_NATIVE_OK :
                                       COFFEE_UART_CONTROL_NATIVE_DIGEST;
}

static coffee_uart_control_native_error_t coffee_uart_control_publish_native(
    const char *session_id, uint32_t expected_generation, uint32_t request_id,
    const coffee_control_plan_t *plan, const uint8_t fingerprint[32],
    coffee_control_request_receipt_t *receipt_snapshot) {
    uint8_t claim_mask = 0;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (plan->enabled[direction]) claim_mask |= (uint8_t)(1U << direction);
    }
    uint8_t lock_mask = 0;
    bool locked[COFFEE_TRANSPORT_PORTS] = {false, false};
    bool settled = false;
    bool lock_failed = false;
    bool control_locked = false;
    bool pending_mask_set = false;
    coffee_uart_control_native_error_t failure = COFFEE_UART_CONTROL_NATIVE_OK;
    coffee_control_request_result_t request_result =
        COFFEE_CONTROL_REQUEST_SESSION;
    uint32_t generation = 0;

    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        failure = COFFEE_UART_CONTROL_NATIVE_BUSY;
        goto control_publish_cleanup;
    }
    bool initial_session_match = control_session_matches_locked(session_id);
    xSemaphoreGive(coffee_uart.control_lock);
    if (!initial_session_match) {
        failure = COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
        goto control_publish_cleanup;
    }
    if (!control_claim_pending_begin(claim_mask)) {
        failure = COFFEE_UART_CONTROL_NATIVE_BARRIER;
        goto control_publish_cleanup;
    }
    pending_mask_set = claim_mask != 0;
    state_lock();
    lock_mask = (uint8_t)(coffee_uart.control_owned_mask | claim_mask);
    state_unlock();

    for (unsigned attempt = 0; attempt < 3 && !settled; attempt++) {
        if (!control_commands_settled(claim_mask)) break;
        memset(locked, 0, sizeof(locked));
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             direction++) {
            if ((lock_mask & (1U << direction)) == 0) continue;
            unsigned target = direction == COFFEE_DIR_LCC_TO_GICAR ? 1 : 0;
            if (coffee_uart.tx_locks[target] == NULL ||
                xSemaphoreTake(coffee_uart.tx_locks[target],
                    pdMS_TO_TICKS(COFFEE_OWNER_API_TIMEOUT_MS)) != pdTRUE) {
                lock_failed = true;
                break;
            }
            locked[direction] = true;
        }
        if (lock_failed) break;
        state_lock();
        settled = generated_commands_settled_locked(claim_mask);
        state_unlock();
        if (!settled) {
            for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
                 direction++) {
                if (locked[direction]) {
                    unsigned port = direction == COFFEE_DIR_LCC_TO_GICAR ? 1 : 0;
                    xSemaphoreGive(coffee_uart.tx_locks[port]);
                    locked[direction] = false;
                }
            }
        }
    }
    if (!settled) {
        failure = lock_failed ? COFFEE_UART_CONTROL_NATIVE_TX_LOCK :
                                COFFEE_UART_CONTROL_NATIVE_UNSETTLED;
        goto control_publish_cleanup;
    }
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        failure = COFFEE_UART_CONTROL_NATIVE_BUSY;
        goto control_publish_cleanup;
    }
    control_locked = true;
    if (!control_session_matches_locked(session_id)) {
        failure = COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
        goto control_publish_cleanup;
    }
    coffee_control_request_receipt_t *receipt_entry = NULL;
    request_result = control_receipt_begin(
        session_id, request_id, 1, fingerprint, &receipt_entry);
    coffee_control_result_t status = COFFEE_CONTROL_ERR_INVALID;
    if (request_result == COFFEE_CONTROL_REQUEST_DUPLICATE) {
        *receipt_snapshot = *receipt_entry;
        receipt_snapshot->duplicate = true;
        status = COFFEE_CONTROL_OK;
        generation = receipt_snapshot->generation;
    } else if (request_result == COFFEE_CONTROL_REQUEST_NEW) {
        status = coffee_control_publish(
            &COFFEE_CONTROL_CORE, session_id, plan, expected_generation,
            (uint64_t)esp_timer_get_time(), &generation);
        receipt_entry->state = status == COFFEE_CONTROL_OK ? 2 : 7;
        receipt_entry->error = status == COFFEE_CONTROL_OK ? 0 : 1;
        receipt_entry->generation = status == COFFEE_CONTROL_OK ? generation :
            coffee_control_generation(&COFFEE_CONTROL_CORE);
        *receipt_snapshot = *receipt_entry;
        generation = receipt_entry->generation;
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    control_locked = false;
    if (pending_mask_set && !control_claim_pending_end(claim_mask))
        failure = COFFEE_UART_CONTROL_NATIVE_BARRIER;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS; direction++) {
        if (locked[direction]) {
            unsigned port = direction == COFFEE_DIR_LCC_TO_GICAR ? 1 : 0;
            xSemaphoreGive(coffee_uart.tx_locks[port]);
            locked[direction] = false;
        }
    }
    pending_mask_set = false;
    goto control_publish_done;

control_publish_cleanup:
    if (control_locked) xSemaphoreGive(coffee_uart.control_lock);
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS; direction++) {
        if (locked[direction]) {
            unsigned port = direction == COFFEE_DIR_LCC_TO_GICAR ? 1 : 0;
            xSemaphoreGive(coffee_uart.tx_locks[port]);
            locked[direction] = false;
        }
    }
    if (pending_mask_set && !control_claim_pending_end(claim_mask) &&
        failure == COFFEE_UART_CONTROL_NATIVE_OK)
        failure = COFFEE_UART_CONTROL_NATIVE_BARRIER_LOST;
control_publish_done:
    if (failure != COFFEE_UART_CONTROL_NATIVE_OK) return failure;
    if (request_result == COFFEE_CONTROL_REQUEST_SESSION)
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    if (request_result < 0) return COFFEE_UART_CONTROL_NATIVE_REQUEST;
    (void)generation;
    return COFFEE_UART_CONTROL_NATIVE_OK;
}

static bool control_auto_stop_program_valid(
    const coffee_control_service_request_t *request) {
    if (request == NULL || !request->auto_stop ||
        request->operation != COFFEE_CONTROL_SERVICE_PROGRAM ||
        request->direction != COFFEE_DIR_GICAR_TO_LCC ||
        request->after_frames != 0 || request->repeat || request->hold ||
        request->step_count != 1 ||
        request->steps[0].duration_frames != 1 ||
        request->auto_stop_run_generation == 0 ||
        request->auto_stop_lifecycle_epoch == 0 ||
        request->auto_stop_shot_id[0] == '\0') return false;
    const coffee_builtin_signal_descriptor_t *button =
        coffee_builtin_signal_descriptor(COFFEE_BUILTIN_SIGNAL_BREW_BUTTON);
    const coffee_builtin_frame_descriptor_t *frame = button == NULL ? NULL :
        coffee_builtin_frame_descriptor(button->frame);
    if (button == NULL || frame == NULL ||
        button->direction != COFFEE_PROTOCOL_DIRECTION_GICAR_TO_LCC ||
        request->descriptors[request->direction].header != frame->header ||
        request->descriptors[request->direction].length != frame->length ||
        (request->steps[0].values[button->offset] & button->mask) !=
            button->mask ||
        COFFEE_CONTROL_CORE.service_generation >= UINT32_MAX - 1U ||
        COFFEE_CONTROL_CORE.candidate_sequence[request->direction] ==
            UINT32_MAX) return false;
    const coffee_control_owner_t *owner = NULL;
    for (unsigned index = 0; index < COFFEE_CONTROL_MAX_OWNERS; index++) {
        const coffee_control_owner_t *candidate =
            &COFFEE_CONTROL_CORE.owners[index];
        if (candidate->active && candidate->owner_id == request->owner_id) {
            owner = candidate;
            break;
        }
    }
    if (owner == NULL || !owner->enabled[request->direction]) return false;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (owner->cancel_generation[direction] == UINT32_MAX ||
            (direction != request->direction && owner->enabled[direction]))
            return false;
        for (unsigned offset = 0; offset < COFFEE_CONTROL_MAX_FRAME_BYTES;
             offset++) {
            const uint8_t expected_mask = direction == request->direction &&
                offset == button->offset ? button->mask : 0U;
            if (owner->masks[direction][offset] != expected_mask)
                return false;
        }
    }
    return true;
}

/* Caller holds control_lock, which serializes this admission and the next
 * frame selection. The pump hook only validates and publishes bounded state. */
static coffee_control_result_t control_apply_service_request_locked(
    const char *session_id, const coffee_control_service_request_t *request,
    uint64_t requested_us, uint64_t *expires_us_out) {
    if (request->auto_stop && !control_auto_stop_program_valid(request))
        return COFFEE_CONTROL_ERR_INVALID;
    coffee_control_result_t status = coffee_control_apply_service_request(
        &COFFEE_CONTROL_CORE, session_id, request, requested_us,
        expires_us_out);
    if (status != COFFEE_CONTROL_OK || !request->auto_stop) return status;

    const uint64_t admitted_us = (uint64_t)esp_timer_get_time();
    if (coffee_data_plane_pump_strength_auto_stop_admit(
            request->auto_stop_shot_id, request->owner_id,
            request->auto_stop_run_generation,
            request->auto_stop_lifecycle_epoch, admitted_us)) return status;

    const coffee_control_result_t cancelled = coffee_control_service_cancel(
        &COFFEE_CONTROL_CORE, session_id, request->owner_id, admitted_us);
    if (expires_us_out != NULL) *expires_us_out = 0;
    return cancelled == COFFEE_CONTROL_OK ? COFFEE_CONTROL_ERR_INVALID :
                                            cancelled;
}

static coffee_uart_control_native_error_t coffee_uart_control_service_native(
    const char *session_id, uint32_t request_id,
    const coffee_control_service_request_t *request,
    const uint8_t *payload, size_t payload_length,
    coffee_uart_control_settled_fn wait_until_settled,
    coffee_control_request_receipt_t *receipt_snapshot) {
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    if (!control_session_matches_locked(session_id)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    }
    uint8_t claim_mask = 0;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (request->enabled[direction])
            claim_mask |= (uint8_t)(1U << direction);
    }
    if (request->operation != COFFEE_CONTROL_SERVICE_CLAIM &&
        request->operation != COFFEE_CONTROL_SERVICE_PROGRAM) {
        for (unsigned owner = 0; owner < COFFEE_CONTROL_MAX_OWNERS; owner++) {
            const coffee_control_owner_t *entry =
                &COFFEE_CONTROL_CORE.owners[owner];
            if (!entry->active || entry->owner_id != request->owner_id) continue;
            for (unsigned direction = 0;
                 direction < COFFEE_TRANSPORT_PORTS; direction++) {
                if (entry->enabled[direction])
                    claim_mask |= (uint8_t)(1U << direction);
            }
        }
    }
    xSemaphoreGive(coffee_uart.control_lock);

    if (!control_claim_pending_begin(claim_mask))
        return COFFEE_UART_CONTROL_NATIVE_BARRIER;
    const bool pending_mask_set = claim_mask != 0;
    if (claim_mask != 0 && !wait_until_settled(claim_mask)) {
        (void)control_claim_pending_end(claim_mask);
        return COFFEE_UART_CONTROL_NATIVE_UNSETTLED;
    }

    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        if (pending_mask_set) (void)control_claim_pending_end(claim_mask);
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    }
    if (!control_session_matches_locked(session_id)) {
        xSemaphoreGive(coffee_uart.control_lock);
        if (pending_mask_set) (void)control_claim_pending_end(claim_mask);
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    }
    uint8_t fingerprint[32];
    if (!control_request_fingerprint(5, NULL, 0, payload, payload_length,
                                     fingerprint)) {
        xSemaphoreGive(coffee_uart.control_lock);
        if (pending_mask_set) (void)control_claim_pending_end(claim_mask);
        return COFFEE_UART_CONTROL_NATIVE_DIGEST;
    }
    coffee_control_request_receipt_t *receipt_entry = NULL;
    coffee_control_request_result_t request_result = control_receipt_begin(
        session_id, request_id, 5, fingerprint, &receipt_entry);
    if (request_result == COFFEE_CONTROL_REQUEST_DUPLICATE) {
        *receipt_snapshot = *receipt_entry;
        receipt_snapshot->duplicate = true;
    } else if (request_result == COFFEE_CONTROL_REQUEST_NEW) {
        uint64_t expires_us = 0;
        const coffee_control_result_t status =
            control_apply_service_request_locked(session_id, request,
                (uint64_t)esp_timer_get_time(), &expires_us);
        receipt_entry->control_result = (uint8_t)status;
        receipt_entry->state = status == COFFEE_CONTROL_OK ? 2 : 7;
        receipt_entry->error = status == COFFEE_CONTROL_OK ? 0 : 1;
        receipt_entry->generation = COFFEE_CONTROL_CORE.service_generation;
        receipt_entry->lease_expires_us = status == COFFEE_CONTROL_OK ?
            expires_us : 0;
        *receipt_snapshot = *receipt_entry;
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (pending_mask_set && !control_claim_pending_end(claim_mask))
        return COFFEE_UART_CONTROL_NATIVE_BARRIER_LOST;

    if (request_result == COFFEE_CONTROL_REQUEST_SESSION)
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    if (request_result < 0) return COFFEE_UART_CONTROL_NATIVE_REQUEST;
    if (request_result == COFFEE_CONTROL_REQUEST_NEW &&
        request->operation == COFFEE_CONTROL_SERVICE_RELEASE &&
        receipt_snapshot->control_result == COFFEE_CONTROL_OK)
        coffee_data_plane_pump_strength_startup_notify();
    return COFFEE_UART_CONTROL_NATIVE_OK;
}

static coffee_uart_control_native_error_t coffee_uart_control_inject_native(
    const char *session_id, coffee_direction_t direction,
    const uint8_t *frame, size_t frame_length, uint32_t request_id,
    uint32_t deadline_ms, coffee_control_request_receipt_t *receipt_snapshot) {
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    if (!control_session_matches_locked(session_id)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    }
    uint8_t metadata[9];
    uint8_t fingerprint[32];
    metadata[0] = (uint8_t)direction;
    control_encode_u32(metadata + 1, deadline_ms);
    control_encode_u32(metadata + 5, (uint32_t)frame_length);
    if (!control_request_fingerprint(2, metadata, sizeof(metadata), frame,
                                     frame_length, fingerprint)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_DIGEST;
    }
    coffee_control_request_receipt_t *receipt_entry = NULL;
    const coffee_control_request_result_t request_result = control_receipt_begin(
        session_id, request_id, 2, fingerprint, &receipt_entry);
    if (request_result == COFFEE_CONTROL_REQUEST_DUPLICATE) {
        *receipt_snapshot = *receipt_entry;
        receipt_snapshot->duplicate = true;
    } else if (request_result == COFFEE_CONTROL_REQUEST_NEW) {
        const coffee_control_result_t status = coffee_control_inject(
            &COFFEE_CONTROL_CORE, session_id, direction, frame, frame_length,
            request_id, (uint64_t)esp_timer_get_time(), deadline_ms);
        receipt_entry->state = status == COFFEE_CONTROL_OK ? 3 : 7;
        receipt_entry->error = status == COFFEE_CONTROL_OK ? 0 : 1;
        receipt_entry->direction = (uint8_t)direction;
        receipt_entry->generation = coffee_control_generation(&COFFEE_CONTROL_CORE);
        *receipt_snapshot = *receipt_entry;
        if (status == COFFEE_CONTROL_OK) {
            control_sync_injection_receipt(direction);
            *receipt_snapshot = *receipt_entry;
        }
    }
    xSemaphoreGive(coffee_uart.control_lock);
    if (request_result == COFFEE_CONTROL_REQUEST_SESSION)
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    return request_result < 0 ? COFFEE_UART_CONTROL_NATIVE_REQUEST :
                               COFFEE_UART_CONTROL_NATIVE_OK;
}

static coffee_uart_control_native_error_t coffee_uart_control_renew_native(
    const char *session_id, uint32_t request_id, uint32_t lease_ms,
    coffee_control_request_receipt_t *receipt_snapshot) {
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    if (!control_session_matches_locked(session_id)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    }
    uint8_t metadata[4];
    uint8_t fingerprint[32];
    control_encode_u32(metadata, lease_ms);
    if (!control_request_fingerprint(3, metadata, sizeof(metadata), NULL, 0,
                                     fingerprint)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_DIGEST;
    }
    coffee_control_request_receipt_t *receipt_entry = NULL;
    const coffee_control_request_result_t request_result = control_receipt_begin(
        session_id, request_id, 3, fingerprint, &receipt_entry);
    if (request_result == COFFEE_CONTROL_REQUEST_DUPLICATE) {
        *receipt_snapshot = *receipt_entry;
        receipt_snapshot->duplicate = true;
    } else if (request_result == COFFEE_CONTROL_REQUEST_NEW) {
        uint64_t expiry = 0;
        const coffee_control_result_t status = coffee_control_renew(
            &COFFEE_CONTROL_CORE, session_id, (uint64_t)esp_timer_get_time(),
            lease_ms, &expiry);
        receipt_entry->state = status == COFFEE_CONTROL_OK ? 2 : 7;
        receipt_entry->error = status == COFFEE_CONTROL_OK ? 0 : 1;
        receipt_entry->generation = coffee_control_generation(&COFFEE_CONTROL_CORE);
        receipt_entry->lease_expires_us = expiry;
        *receipt_snapshot = *receipt_entry;
    }
    xSemaphoreGive(coffee_uart.control_lock);
    if (request_result == COFFEE_CONTROL_REQUEST_SESSION)
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    return request_result < 0 ? COFFEE_UART_CONTROL_NATIVE_REQUEST :
                               COFFEE_UART_CONTROL_NATIVE_OK;
}

static coffee_uart_control_native_error_t coffee_uart_control_close_native(
    const char *session_id, uint32_t request_id,
    coffee_uart_control_revoke_fn revoke_runtime,
    coffee_control_request_receipt_t *receipt_snapshot) {
    revoke_runtime(session_id);
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    if (!control_session_matches_locked(session_id)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    }
    uint8_t fingerprint[32];
    if (!control_request_fingerprint(4, NULL, 0, NULL, 0, fingerprint)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_DIGEST;
    }
    coffee_control_request_receipt_t *receipt_entry = NULL;
    const coffee_control_request_result_t request_result = control_receipt_begin(
        session_id, request_id, 4, fingerprint, &receipt_entry);
    coffee_control_result_t status = COFFEE_CONTROL_ERR_INVALID;
    if (request_result == COFFEE_CONTROL_REQUEST_DUPLICATE) {
        *receipt_snapshot = *receipt_entry;
        receipt_snapshot->duplicate = true;
        status = COFFEE_CONTROL_OK;
    } else if (request_result == COFFEE_CONTROL_REQUEST_NEW) {
        status = coffee_control_close(&COFFEE_CONTROL_CORE, session_id);
        receipt_entry->state = status == COFFEE_CONTROL_OK ? 8 : 7;
        receipt_entry->error = status == COFFEE_CONTROL_OK ? 0 : 1;
        receipt_entry->generation = coffee_control_generation(&COFFEE_CONTROL_CORE);
        receipt_entry->lease_expires_us = COFFEE_CONTROL_CORE.session.lease_expires_us;
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS; direction++)
            control_sync_injection_receipt(direction);
        *receipt_snapshot = *receipt_entry;
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (request_result == COFFEE_CONTROL_REQUEST_SESSION)
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    if (request_result < 0) return COFFEE_UART_CONTROL_NATIVE_REQUEST;
    if (status == COFFEE_CONTROL_OK)
        coffee_data_plane_pump_strength_startup_notify();
    return COFFEE_UART_CONTROL_NATIVE_OK;
}

static coffee_uart_control_native_error_t coffee_uart_control_status_native(
    const char *session_id, coffee_uart_control_status_t *status) {
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    if (!control_session_matches_locked(session_id)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    }
    status->active = COFFEE_CONTROL_CORE.session.active;
    status->expired = COFFEE_CONTROL_CORE.session.expired;
    status->run_generation = COFFEE_CONTROL_CORE.session.run_generation;
    status->lease_expires_us = COFFEE_CONTROL_CORE.session.lease_expires_us;
    status->now_us = (uint64_t)esp_timer_get_time();
    status->lease_expiry_service_delay_us =
        COFFEE_CONTROL_CORE.session.expiry_service_delay_us;
    status->generation = coffee_control_generation(&COFFEE_CONTROL_CORE);
    status->observation_lost = COFFEE_CONTROL_CORE.observation_lost;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS; direction++) {
        coffee_control_framer_t *framer = &COFFEE_CONTROL_CORE.framers[direction];
        const coffee_control_injection_t *injection =
            &COFFEE_CONTROL_CORE.injections[direction];
        status->directions[direction].enabled = (uint8_t)
            coffee_control_direction_enabled(&COFFEE_CONTROL_CORE,
                (coffee_direction_t)direction);
        status->directions[direction].adopted_generation =
            COFFEE_CONTROL_CORE.adopted_generation[direction];
        status->directions[direction].malformed = framer->malformed;
        status->directions[direction].hold_expired = framer->hold_expired;
        status->directions[direction].matches = framer->matches;
        status->directions[direction].edits = framer->edits;
        status->directions[direction].drops = framer->drops;
        status->directions[direction].expiry_service_delay_us =
            COFFEE_CONTROL_CORE.expiry_service_delay_us[direction];
        status->directions[direction].injection_pending = injection->pending;
        status->directions[direction].injection_state = injection->state;
        status->directions[direction].injection_request_id = injection->request_id;
        status->directions[direction].injection_deadline_us =
            injection->deadline_us;
    }
    xSemaphoreGive(coffee_uart.control_lock);
    return COFFEE_UART_CONTROL_NATIVE_OK;
}

static coffee_uart_control_native_error_t coffee_uart_control_receipt_native(
    const char *session_id, uint32_t request_id,
    coffee_control_request_receipt_t *snapshot) {
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    const bool matches = control_session_matches_locked(session_id);
    coffee_control_request_receipt_t *entry = matches ?
        control_receipt_find(session_id, request_id) : NULL;
    if (entry != NULL) *snapshot = *entry;
    else {
        memset(snapshot, 0, sizeof(*snapshot));
        snapshot->request_id = request_id;
        snapshot->state = 0;
        snapshot->generation = coffee_control_generation(&COFFEE_CONTROL_CORE);
        snapshot->error = matches &&
            request_id <= coffee_uart.control_ledger.watermark ? 6 : 0;
    }
    xSemaphoreGive(coffee_uart.control_lock);
    return matches ? COFFEE_UART_CONTROL_NATIVE_OK :
                     COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
}

static coffee_uart_control_native_error_t coffee_uart_control_poll_native(
    const char *session_id, uint8_t limit, coffee_control_poll_t *poll) {
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return COFFEE_UART_CONTROL_NATIVE_BUSY;
    if (!control_session_matches_locked(session_id)) {
        xSemaphoreGive(coffee_uart.control_lock);
        return COFFEE_UART_CONTROL_NATIVE_STALE_SESSION;
    }
    const coffee_control_result_t status = coffee_control_poll(
        &COFFEE_CONTROL_CORE, limit, poll);
    xSemaphoreGive(coffee_uart.control_lock);
    return status == COFFEE_CONTROL_OK ? COFFEE_UART_CONTROL_NATIVE_OK :
                                         COFFEE_UART_CONTROL_NATIVE_POLL_REJECTED;
}

bool coffee_uart_control_auto_stop_cancel(uint32_t owner_id) {
    if (owner_id == 0 || coffee_uart.control_lock == NULL ||
        coffee_uart.control_core == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    bool cancelled = false;
    if (COFFEE_CONTROL_CORE.session.active) {
        const coffee_control_result_t result = coffee_control_service_cancel(
            &COFFEE_CONTROL_CORE, COFFEE_CONTROL_CORE.session.session_id,
            owner_id, (uint64_t)esp_timer_get_time());
        if (result == COFFEE_CONTROL_OK) {
            control_sync_owned_mask_locked();
            cancelled = true;
        }
    }
    xSemaphoreGive(coffee_uart.control_lock);
    return cancelled;
}

bool coffee_uart_preinfusion_update(const char *shot_id,
    uint32_t generation, bool active, bool pump_enabled) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const coffee_control_result_t result =
        coffee_control_preinfusion_update(&COFFEE_CONTROL_CORE, shot_id,
            generation, COFFEE_BREW_OUTPUT_OWNER_ID, active, pump_enabled,
            (uint64_t)esp_timer_get_time());
    if (result == COFFEE_CONTROL_OK) control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return result == COFFEE_CONTROL_OK;
}

bool coffee_uart_preinfusion_stop_request(const char *shot_id,
                                          uint32_t generation) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const coffee_control_result_t result =
        coffee_control_preinfusion_stop_request(&COFFEE_CONTROL_CORE,
            shot_id, generation, (uint64_t)esp_timer_get_time());
    if (result == COFFEE_CONTROL_OK) control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return result == COFFEE_CONTROL_OK;
}
