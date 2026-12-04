coffee_control_result_t coffee_control_renew(
    coffee_control_core_t *core, const char *session_id,
    uint64_t now_us, uint32_t lease_ms, uint64_t *expires_us_out) {
    if (core == NULL || session_id == NULL ||
        lease_ms < COFFEE_CONTROL_MIN_LEASE_MS ||
        lease_ms > COFFEE_CONTROL_MAX_LEASE_MS) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    core->session.lease_expires_us = now_us + (uint64_t)lease_ms * 1000U;
    if (expires_us_out != NULL) {
        *expires_us_out = core->session.lease_expires_us;
    }
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_inject(
    coffee_control_core_t *core, const char *session_id,
    coffee_direction_t direction, const uint8_t *frame, size_t length,
    uint32_t request_id, uint64_t now_us, uint32_t deadline_ms) {
    if (core == NULL || session_id == NULL || !valid_direction(direction) ||
        frame == NULL || request_id == 0 ||
        deadline_ms < COFFEE_CONTROL_MIN_LEASE_MS ||
        deadline_ms > COFFEE_CONTROL_MAX_LEASE_MS) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    if (core->session.service_session) return COFFEE_CONTROL_ERR_BUSY;
    coffee_control_plan_t *plan = &core->banks[core->active_bank].plan;
    if (!plan->enabled[direction] || !coffee_control_validate_frame(
            &plan->descriptors[direction], frame, length)) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    coffee_control_injection_t *injection = &core->injections[direction];
    if (injection->pending) return COFFEE_CONTROL_ERR_BUSY;
    memset(injection, 0, sizeof(*injection));
    injection->pending = true;
    injection->request_id = request_id;
    injection->deadline_us = now_us + (uint64_t)deadline_ms * 1000U;
    injection->state = 1;
    injection->length = (uint8_t)length;
    memcpy(injection->bytes, frame, length);
    return COFFEE_CONTROL_OK;
}

bool coffee_control_take_injection(coffee_control_core_t *core,
                                   coffee_direction_t direction,
                                   uint32_t boundary_frame_id,
                                   uint64_t now_us,
                                   coffee_control_event_t *event) {
    if (core == NULL || event == NULL || !valid_direction(direction) ||
        boundary_frame_id == 0) return false;
    coffee_control_injection_t *injection = &core->injections[direction];
    if (!injection->pending) return false;
    if (!session_live(core, now_us) || now_us >= injection->deadline_us) {
        injection->pending = false;
        injection->state = 4;
        injection->error = now_us >= injection->deadline_us ? 3 : 2;
        return false;
    }
    memset(event, 0, sizeof(*event));
    event->ready = true;
    event->control_action = true;
    event->injection = true;
    event->direction = (uint8_t)direction;
    event->length = injection->length;
    event->output_length = injection->length;
    event->request_id = injection->request_id;
    event->frame_id = boundary_frame_id;
    event->generation = core->banks[core->active_bank].plan.generation;
    event->rx_us = now_us;
    event->action = COFFEE_CONTROL_ACTION_PASS;
    memcpy(event->session_id, core->session.session_id,
           sizeof(event->session_id));
    memcpy(event->original, injection->bytes, injection->length);
    memcpy(event->output, injection->bytes, injection->length);
    injection->pending = false;
    injection->state = 2;
    injection->boundary_frame_id = boundary_frame_id;
    return true;
}

void coffee_control_finish_injection(coffee_control_core_t *core,
                                     coffee_direction_t direction,
                                     uint32_t request_id, size_t enqueued,
                                     bool complete, bool cancelled) {
    if (core == NULL || !valid_direction(direction)) return;
    coffee_control_injection_t *injection = &core->injections[direction];
    if (injection->request_id != request_id) return;
    injection->enqueued = enqueued > UINT16_MAX ? UINT16_MAX :
        (uint16_t)enqueued;
    injection->state = complete ? 3 : 4;
    injection->error = complete ? 0 :
        cancelled && enqueued == 0 ? 2 : 4;
}
