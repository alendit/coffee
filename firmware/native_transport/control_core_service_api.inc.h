coffee_control_result_t coffee_control_service_claim(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    const bool enabled[COFFEE_TRANSPORT_PORTS],
    const coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS],
    const uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES],
    uint64_t now_us, uint32_t lease_ms) {
    if (core == NULL || session_id == NULL || owner_id == 0 ||
        enabled == NULL || descriptors == NULL || masks == NULL ||
        lease_ms < COFFEE_CONTROL_MIN_LEASE_MS ||
        lease_ms > COFFEE_CONTROL_MAX_LEASE_MS) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    steam_water_expire_if_due(core, now_us);
    service_expire_owners(core, now_us);
    if (preinfusion_masks_conflict(&core->preinfusion, masks))
        return COFFEE_CONTROL_ERR_BUSY;
    if (core->service_generation == UINT32_MAX) {
        return COFFEE_CONTROL_ERR_CAPACITY;
    }
    const coffee_control_plan_t *plan =
        &core->banks[core->active_bank].plan;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (plan->enabled[direction]) return COFFEE_CONTROL_ERR_BUSY;
    }
    if (service_owner_index(core, owner_id) >= 0) {
        return COFFEE_CONTROL_ERR_BUSY;
    }

    bool has_fields = false;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (!enabled[direction]) {
            for (unsigned offset = 0; offset < COFFEE_CONTROL_MAX_FRAME_BYTES;
                 offset++) {
                if (masks[direction][offset] != 0) {
                    return COFFEE_CONTROL_ERR_INVALID;
                }
            }
            continue;
        }
        has_fields = true;
        const coffee_control_descriptor_t *descriptor = &descriptors[direction];
        if (!coffee_control_validate_descriptor(descriptor)) {
            return COFFEE_CONTROL_ERR_INVALID;
        }
        if (core->steam_water.active &&
            !descriptor_equal(descriptor,
                &core->steam_water.descriptors[direction]))
            return COFFEE_CONTROL_ERR_CONFLICT;
        if (core->session_descriptor_set[direction] &&
            !descriptor_equal(&core->session_descriptors[direction],
                              descriptor)) {
            return COFFEE_CONTROL_ERR_PROFILE;
        }
        bool owns_bits = false;
        for (unsigned offset = 0; offset < descriptor->length; offset++) {
            uint8_t mask = masks[direction][offset];
            if (mask != 0 && (mask &
                    (uint8_t)~descriptor->editable_mask[offset]) != 0) {
                return COFFEE_CONTROL_ERR_INVALID;
            }
            owns_bits = owns_bits || mask != 0;
        }
        for (unsigned offset = descriptor->length;
             offset < COFFEE_CONTROL_MAX_FRAME_BYTES; offset++) {
            if (masks[direction][offset] != 0) {
                return COFFEE_CONTROL_ERR_INVALID;
            }
        }
        if (!owns_bits) return COFFEE_CONTROL_ERR_INVALID;
        if (core->steam_water.active) {
            for (unsigned offset = 0; offset < descriptor->length; ++offset) {
                if ((masks[direction][offset] &
                     core->steam_water.masks[direction][offset]) != 0)
                    return COFFEE_CONTROL_ERR_CONFLICT;
            }
        }
        for (unsigned existing = 0; existing < COFFEE_CONTROL_MAX_OWNERS;
             existing++) {
            const coffee_control_owner_t *other = &core->owners[existing];
            if (!other->active || !other->enabled[direction]) continue;
            if (!descriptor_equal(&other->descriptors[direction], descriptor)) {
                if (other->descriptors[direction].header == descriptor->header) {
                    return COFFEE_CONTROL_ERR_PROFILE;
                }
                continue;
            }
            for (unsigned offset = 0; offset < descriptor->length; offset++) {
                if ((masks[direction][offset] &
                     other->masks[direction][offset]) != 0) {
                    return COFFEE_CONTROL_ERR_CONFLICT;
                }
            }
        }
    }
    if (!has_fields) return COFFEE_CONTROL_ERR_INVALID;
    int slot = -1;
    for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; i++) {
        if (!core->owners[i].active) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) return COFFEE_CONTROL_ERR_CAPACITY;
    if (core->next_owner_token == UINT32_MAX)
        return COFFEE_CONTROL_ERR_CAPACITY;
    if (core->startup_prime.active &&
        startup_prime_service_masks_conflict(enabled, masks)) {
        coffee_control_startup_prime_preempt(core);
    }
    coffee_control_owner_t *owner = &core->owners[slot];
    memset(owner, 0, sizeof(*owner));
    owner->active = true;
    owner->owner_id = owner_id;
    owner->token = ++core->next_owner_token;
    owner->lease_expires_us = now_us + (uint64_t)lease_ms * 1000U;
    memcpy(owner->enabled, enabled, sizeof(owner->enabled));
    memcpy(owner->descriptors, descriptors, sizeof(owner->descriptors));
    memcpy(owner->masks, masks, sizeof(owner->masks));
    core->service_mode = true;
    core->service_generation++;
    service_rebuild_descriptors(core);
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_service_program(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    coffee_direction_t direction, uint32_t after_frames, bool repeat,
    bool hold, uint8_t step_count,
    const coffee_control_program_step_t *steps, uint64_t now_us) {
    if (core == NULL || session_id == NULL || owner_id == 0 ||
        !valid_direction(direction) || steps == NULL || step_count == 0 ||
        step_count > COFFEE_CONTROL_MAX_PROGRAM_STEPS ||
        (hold && (repeat || step_count != 1))) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    service_expire_owners(core, now_us);
    int index = service_owner_index(core, owner_id);
    if (index < 0) return COFFEE_CONTROL_ERR_SESSION;
    coffee_control_owner_t *owner = &core->owners[index];
    if (!owner->enabled[direction]) return COFFEE_CONTROL_ERR_PROFILE;
    if (core->service_generation == UINT32_MAX ||
        core->candidate_sequence[direction] == UINT32_MAX) {
        return COFFEE_CONTROL_ERR_CAPACITY;
    }
    const coffee_control_descriptor_t *descriptor =
        &owner->descriptors[direction];
    for (unsigned step = 0; step < step_count; step++) {
        if (steps[step].duration_frames == 0) {
            return COFFEE_CONTROL_ERR_INVALID;
        }
        for (unsigned offset = 0; offset < descriptor->length; offset++) {
            uint8_t mask = owner->masks[direction][offset];
            if ((steps[step].values[offset] & (uint8_t)~mask) != 0) {
                return COFFEE_CONTROL_ERR_INVALID;
            }
        }
        for (unsigned offset = descriptor->length;
             offset < COFFEE_CONTROL_MAX_FRAME_BYTES; offset++) {
            if (steps[step].values[offset] != 0) {
                return COFFEE_CONTROL_ERR_INVALID;
            }
        }
    }
    coffee_control_program_t next = {0};
    next.active = true;
    next.repeat = repeat;
    next.hold = hold;
    next.kind = COFFEE_CONTROL_PROGRAM_SEQUENCE;
    next.generation = core->service_generation + 1U;
    next.first_candidate_sequence =
        core->candidate_sequence[direction] + 1U;
    next.frames_to_skip = after_frames;
    next.data.sequence.step_count = step_count;
    next.data.sequence.frames_remaining = steps[0].duration_frames;
    memcpy(next.data.sequence.steps, steps,
           step_count * sizeof(coffee_control_program_step_t));
    owner->programs[direction] = next;
    core->service_generation++;
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_service_program_window(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    coffee_direction_t direction, uint64_t origin_us, uint32_t period_us,
    uint32_t on_us, uint8_t value_offset, uint8_t on_value,
    uint64_t now_us) {
    if (core == NULL || session_id == NULL || owner_id == 0 ||
        !valid_direction(direction) || period_us == 0 || on_us > period_us) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    service_expire_owners(core, now_us);
    int index = service_owner_index(core, owner_id);
    if (index < 0) return COFFEE_CONTROL_ERR_SESSION;
    coffee_control_owner_t *owner = &core->owners[index];
    if (!owner->enabled[direction]) return COFFEE_CONTROL_ERR_PROFILE;
    const coffee_control_descriptor_t *descriptor =
        &owner->descriptors[direction];
    if (value_offset >= descriptor->length ||
        (on_value & (uint8_t)~owner->masks[direction][value_offset]) != 0) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (core->service_generation == UINT32_MAX ||
        core->candidate_sequence[direction] == UINT32_MAX) {
        return COFFEE_CONTROL_ERR_CAPACITY;
    }
    coffee_control_program_t next = {0};
    next.active = true;
    next.hold = true;
    next.kind = COFFEE_CONTROL_PROGRAM_WINDOW;
    next.generation = core->service_generation + 1U;
    next.first_candidate_sequence =
        core->candidate_sequence[direction] + 1U;
    next.data.window.origin_us = origin_us;
    next.data.window.period_us = period_us;
    next.data.window.on_us = on_us;
    next.data.window.value_offset = value_offset;
    next.data.window.on_value = on_value;
    owner->programs[direction] = next;
    core->service_generation++;
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_service_cancel(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    uint64_t now_us) {
    if (core == NULL || session_id == NULL || owner_id == 0) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    service_expire_owners(core, now_us);
    int index = service_owner_index(core, owner_id);
    if (index < 0) return COFFEE_CONTROL_ERR_SESSION;
    if (core->service_generation == UINT32_MAX) {
        return COFFEE_CONTROL_ERR_CAPACITY;
    }
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (core->owners[index].cancel_generation[direction] == UINT32_MAX) {
            return COFFEE_CONTROL_ERR_CAPACITY;
        }
        core->owners[index].cancel_generation[direction]++;
    }
    memset(core->owners[index].programs, 0,
           sizeof(core->owners[index].programs));
    core->service_generation++;
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_service_renew(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    uint64_t now_us, uint32_t lease_ms, uint64_t *expires_us_out) {
    if (core == NULL || session_id == NULL || owner_id == 0 ||
        lease_ms < COFFEE_CONTROL_MIN_LEASE_MS ||
        lease_ms > COFFEE_CONTROL_MAX_LEASE_MS) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    service_expire_owners(core, now_us);
    int index = service_owner_index(core, owner_id);
    if (index < 0) return COFFEE_CONTROL_ERR_EXPIRED;
    core->owners[index].lease_expires_us = now_us +
        (uint64_t)lease_ms * 1000U;
    if (expires_us_out != NULL) {
        *expires_us_out = core->owners[index].lease_expires_us;
    }
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_service_release(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    uint64_t now_us) {
    if (core == NULL || session_id == NULL || owner_id == 0) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    service_expire_owners(core, now_us);
    int index = service_owner_index(core, owner_id);
    if (index < 0) return COFFEE_CONTROL_ERR_SESSION;
    if (core->service_generation == UINT32_MAX) {
        return COFFEE_CONTROL_ERR_CAPACITY;
    }
    service_remove_owner(core, (unsigned)index);
    core->service_generation++;
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_service_cleaning_handoff(
    coffee_control_core_t *core, const char *session_id,
    const coffee_control_descriptor_t *gicar_descriptor, uint64_t now_us) {
    const coffee_direction_t direction = COFFEE_DIR_GICAR_TO_LCC;
    bool enabled[COFFEE_TRANSPORT_PORTS] = {0};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {0};
    uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    enabled[direction] = true;
    descriptors[direction] = *gicar_descriptor;
    masks[direction][1] = 0x20U;
    coffee_control_result_t result = coffee_control_service_claim(core,
        session_id, COFFEE_BREW_OWNER_ID, enabled, descriptors, masks, now_us, 500U);
    if (result != COFFEE_CONTROL_OK) return result;

    // The LCC sees Brew down first, then Hot Water while Brew stays down.
    const coffee_control_program_step_t water[] = {
        {.duration_frames = 1U},
        {.duration_frames = 1U, .values = {[1] = 0x20U}},
    };
    const coffee_control_program_step_t brew = {
        .duration_frames = 2U, .values = {[1] = 0x08U},
    };
    result = coffee_control_service_program(core, session_id,
        COFFEE_BREW_OWNER_ID, direction, 0U, false, false, 2U, water, now_us);
    if (result == COFFEE_CONTROL_OK) {
        result = coffee_control_service_program(core, session_id,
            COFFEE_BREW_BUTTON_OWNER_ID, direction, 0U, false, false, 1U,
            &brew, now_us);
    }
    if (result != COFFEE_CONTROL_OK) {
        (void)coffee_control_service_release(core, session_id,
            COFFEE_BREW_OWNER_ID, now_us);
    }
    return result;
}

coffee_control_result_t coffee_control_apply_service_request(
    coffee_control_core_t *core, const char *session_id,
    const coffee_control_service_request_t *request, uint64_t now_us,
    uint64_t *expires_us_out) {
    if (core == NULL || session_id == NULL || request == NULL) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (expires_us_out != NULL) *expires_us_out = 0;
    switch (request->operation) {
        case COFFEE_CONTROL_SERVICE_CLAIM:
            return coffee_control_service_claim(core, session_id,
                request->owner_id, request->enabled, request->descriptors,
                request->masks, now_us, request->lease_ms);
        case COFFEE_CONTROL_SERVICE_PROGRAM: {
            if (request->direction >= COFFEE_TRANSPORT_PORTS) {
                return COFFEE_CONTROL_ERR_INVALID;
            }
            int index = service_owner_index(core, request->owner_id);
            if (index < 0 ||
                !core->owners[index].enabled[request->direction] ||
                !descriptor_equal(
                    &core->owners[index].descriptors[request->direction],
                    &request->descriptors[request->direction])) {
                return COFFEE_CONTROL_ERR_PROFILE;
            }
            return coffee_control_service_program(core, session_id,
                request->owner_id,
                (coffee_direction_t)request->direction,
                request->after_frames, request->repeat, request->hold,
                request->step_count, request->steps, now_us);
        }
        case COFFEE_CONTROL_SERVICE_CANCEL:
            return coffee_control_service_cancel(core, session_id,
                request->owner_id, now_us);
        case COFFEE_CONTROL_SERVICE_RENEW:
            return coffee_control_service_renew(core, session_id,
                request->owner_id, now_us, request->lease_ms,
                expires_us_out);
        case COFFEE_CONTROL_SERVICE_RELEASE:
            return coffee_control_service_release(core, session_id,
                request->owner_id, now_us);
        default:
            return COFFEE_CONTROL_ERR_INVALID;
    }
}
