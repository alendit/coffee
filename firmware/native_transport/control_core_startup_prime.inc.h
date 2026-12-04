void coffee_control_core_init(coffee_control_core_t *core) {
    if (core == NULL) return;
    memset(core, 0, sizeof(*core));
}

static void revoke_session(coffee_control_core_t *core, bool expired) {
    core->session.active = false;
    core->session.expired = expired;
    core->session.service_session = false;
    memset(core->owners, 0, sizeof(core->owners));
    memset(core->service_descriptors, 0, sizeof(core->service_descriptors));
    memset(core->service_descriptor_set, 0,
           sizeof(core->service_descriptor_set));
    core->service_mode = false;
}

static bool session_live(coffee_control_core_t *core, uint64_t now_us) {
    if (core->session.active && now_us >= core->session.lease_expires_us) {
        core->session.expiry_service_delay_us =
            now_us - core->session.lease_expires_us;
        revoke_session(core, true);
    }
    return core->session.active && !core->session.expired;
}

static bool startup_prime_owner_masks_pump_or_valve(
    const coffee_control_owner_t *owner) {
    const uint8_t pump_valve_mask =
        COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
        COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK;
    return owner != NULL && owner->active &&
        owner->enabled[COFFEE_DIR_LCC_TO_GICAR] &&
        (owner->masks[COFFEE_DIR_LCC_TO_GICAR][2] & pump_valve_mask) != 0;
}

static bool startup_prime_service_masks_conflict(
    const bool enabled[COFFEE_TRANSPORT_PORTS],
    const uint8_t masks[COFFEE_TRANSPORT_PORTS]
                      [COFFEE_CONTROL_MAX_FRAME_BYTES]) {
    const uint8_t pump_valve_mask =
        COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
        COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK;
    return enabled[COFFEE_DIR_LCC_TO_GICAR] &&
        (masks[COFFEE_DIR_LCC_TO_GICAR][2] & pump_valve_mask) != 0;
}

static bool startup_prime_has_pump_valve_owner(
    const coffee_control_core_t *core, uint64_t now_us) {
    if (core == NULL) return false;
    for (unsigned owner = 0; owner < COFFEE_CONTROL_MAX_OWNERS; owner++) {
        const coffee_control_owner_t *candidate = &core->owners[owner];
        if (candidate->lease_expires_us > now_us &&
            startup_prime_owner_masks_pump_or_valve(candidate)) return true;
    }
    return false;
}

static bool startup_prime_has_manual_owner(coffee_control_core_t *core,
                                           uint64_t now_us) {
    if (session_live(core, now_us) && !core->session.service_session)
        return true;
    service_expire_owners(core, now_us);
    return startup_prime_has_pump_valve_owner(core, now_us);
}

static bool startup_prime_queue_safe_off(
    coffee_control_core_t *core, uint32_t generation,
    const uint8_t *forwarded, uint8_t length) {
    if (core == NULL || forwarded == NULL || generation == 0 ||
        core->startup_prime.generation != generation ||
        length < 3U || length > COFFEE_CONTROL_MAX_FRAME_BYTES ||
        length != core->startup_prime.descriptor.length) return false;
    const bool output_was_on = (forwarded[2] &
        (COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
         COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK)) != 0;
    if (!output_was_on) return false;
    coffee_control_startup_prime_t *prime = &core->startup_prime;
    memcpy(prime->last_forwarded, forwarded, length);
    prime->last_forwarded_length = length;
    prime->last_forwarded_valid = true;
    memcpy(prime->safe_off_frame, forwarded, length);
    prime->safe_off_frame[2] &= (uint8_t)~(
        COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
        COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK);
    prime->safe_off_frame[prime->descriptor.checksum_offset] = checksum(
        &prime->descriptor, prime->safe_off_frame);
    prime->safe_off_generation = generation;
    prime->safe_off_after_frame_id = core->frame_sequence;
    prime->safe_off_pending = true;
    return true;
}

void coffee_control_startup_prime_preempt(coffee_control_core_t *core) {
    if (core == NULL) return;
    if (!core->startup_prime.active) return;
    (void)coffee_control_startup_prime_release(core,
        core->startup_prime.generation, 0, true);
}

bool coffee_control_startup_prime_generated_command_allowed(
    coffee_control_core_t *core, coffee_direction_t direction,
    uint64_t now_us) {
    return core != NULL && direction == COFFEE_DIR_LCC_TO_GICAR &&
        !core->startup_prime.active &&
        core->startup_prime.safe_off_pending &&
        !startup_prime_has_manual_owner(core, now_us);
}

coffee_control_result_t coffee_control_startup_prime_claim(
    coffee_control_core_t *core, uint64_t now_us,
    uint32_t setup_timeout_us, uint32_t *generation_out) {
    if (core == NULL || generation_out == NULL || setup_timeout_us == 0 ||
        setup_timeout_us > COFFEE_CONTROL_STARTUP_PRIME_SETUP_MAX_US) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (startup_prime_has_manual_owner(core, now_us))
        return COFFEE_CONTROL_ERR_BUSY;
    steam_water_expire_if_due(core, now_us);
    if (core->steam_water.active) return COFFEE_CONTROL_ERR_BUSY;
    if (core->startup_prime.active || core->startup_prime.safe_off_pending ||
        core->candidate_sequence[COFFEE_DIR_LCC_TO_GICAR] == UINT32_MAX ||
        core->service_generation == UINT32_MAX) {
        return COFFEE_CONTROL_ERR_BUSY;
    }
    const coffee_builtin_frame_descriptor_t *builtin =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    const coffee_builtin_frame_descriptor_t *gicar =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    if (builtin == NULL || gicar == NULL ||
        builtin->length > COFFEE_CONTROL_MAX_FRAME_BYTES ||
        gicar->length > COFFEE_CONTROL_MAX_FRAME_BYTES)
        return COFFEE_CONTROL_ERR_PROFILE;

    uint32_t generation = core->startup_prime.generation;
    if (generation == UINT32_MAX) return COFFEE_CONTROL_ERR_CAPACITY;
    ++generation;
    if (generation == 0) generation = 1;
    coffee_control_startup_prime_t next = {0};
    next.active = true;
    next.generation = generation;
    next.setup_deadline_us = now_us + setup_timeout_us;
    next.first_candidate_sequence =
        core->candidate_sequence[COFFEE_DIR_LCC_TO_GICAR] + 1U;
    next.descriptor.length = builtin->length;
    next.descriptor.header = builtin->header;
    next.descriptor.checksum_start = builtin->checksum_start;
    next.descriptor.checksum_end = builtin->checksum_end;
    next.descriptor.checksum_offset = builtin->checksum_offset;
    next.descriptor.checksum_mask = builtin->checksum_mask;
    next.descriptor.hold_us = builtin->hold_us;
    memcpy(next.descriptor.editable_mask, builtin->editable_mask,
           builtin->length);
    next.gicar_descriptor.length = gicar->length;
    next.gicar_descriptor.header = gicar->header;
    next.gicar_descriptor.checksum_start = gicar->checksum_start;
    next.gicar_descriptor.checksum_end = gicar->checksum_end;
    next.gicar_descriptor.checksum_offset = gicar->checksum_offset;
    next.gicar_descriptor.checksum_mask = gicar->checksum_mask;
    next.gicar_descriptor.hold_us = gicar->hold_us;
    memcpy(next.gicar_descriptor.editable_mask, gicar->editable_mask,
           gicar->length);
    core->startup_prime = next;
    core->service_generation++;
    *generation_out = generation;
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_startup_prime_start(
    coffee_control_core_t *core, uint32_t generation, uint64_t now_us,
    uint32_t on_us) {
    if (core == NULL || generation == 0 || on_us == 0 ||
        on_us > COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US)
        return COFFEE_CONTROL_ERR_INVALID;
    if (!core->startup_prime.active ||
        core->startup_prime.generation != generation ||
        core->startup_prime.programmed ||
        now_us >= core->startup_prime.setup_deadline_us ||
        startup_prime_has_manual_owner(core, now_us))
        return COFFEE_CONTROL_ERR_SESSION;
    if (core->service_generation == UINT32_MAX)
        return COFFEE_CONTROL_ERR_CAPACITY;
    core->startup_prime.programmed = true;
    core->startup_prime.pulse_started_us = now_us;
    core->startup_prime.lease_expires_us = now_us + on_us;
    core->service_generation++;
    return COFFEE_CONTROL_OK;
}

bool coffee_control_startup_prime_current(
    const coffee_control_core_t *core, uint32_t generation,
    uint64_t now_us) {
    if (core == NULL || generation == 0 ||
        !core->startup_prime.active ||
        core->startup_prime.generation != generation ||
        (core->session.active &&
         now_us < core->session.lease_expires_us &&
         !core->session.service_session) ||
        startup_prime_has_pump_valve_owner(core, now_us)) return false;
    const uint64_t deadline = core->startup_prime.programmed ?
        core->startup_prime.lease_expires_us :
        core->startup_prime.setup_deadline_us;
    return now_us < deadline;
}

bool coffee_control_startup_prime_observes_direction(
    const coffee_control_core_t *core, coffee_direction_t direction) {
    return core != NULL && direction == COFFEE_DIR_GICAR_TO_LCC &&
        (core->startup_prime.active ||
         core->startup_prime.safe_off_pending);
}

bool coffee_control_startup_prime_release(
    coffee_control_core_t *core, uint32_t generation, uint64_t now_us,
    bool queue_safe_off) {
    (void)now_us;
    if (core == NULL || generation == 0 ||
        core->startup_prime.generation != generation) return false;
    if (!core->startup_prime.active &&
        core->startup_prime.safe_off_pending) return true;
    if (!core->startup_prime.active) return false;
    const coffee_control_startup_prime_t *prime = &core->startup_prime;
    const bool output_was_on = prime->last_forwarded_valid &&
        prime->last_forwarded_length >= 3U &&
        (prime->last_forwarded[2] &
            (COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
             COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK)) != 0;
    core->startup_prime.active = false;
    core->startup_prime.programmed = false;
    core->startup_prime.safe_off_pending = false;
    if (queue_safe_off && output_was_on)
        (void)startup_prime_queue_safe_off(core, generation,
            prime->last_forwarded, prime->last_forwarded_length);
    if (core->service_generation != UINT32_MAX)
        core->service_generation++;
    return core->startup_prime.safe_off_pending;
}

coffee_control_result_t coffee_control_open_with_role(
    coffee_control_core_t *core, const char *session_id,
    const char *runtime_id, const char *profile_revision,
    uint32_t run_generation, uint64_t now_us, uint32_t lease_ms,
    bool service_session) {
    if (core == NULL || !identity_valid(session_id,
            COFFEE_CONTROL_SESSION_ID_BYTES) ||
        !identity_valid(runtime_id, COFFEE_CONTROL_RUNTIME_ID_BYTES) ||
        !identity_valid(profile_revision,
            COFFEE_CONTROL_PROFILE_REVISION_BYTES) ||
        run_generation == 0 || lease_ms < COFFEE_CONTROL_MIN_LEASE_MS ||
        lease_ms > COFFEE_CONTROL_MAX_LEASE_MS) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (core->session.active) return COFFEE_CONTROL_ERR_BUSY;
    if (core->session.session_id[0] != '\0' &&
        identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if ((core->framers[direction].candidate.pinned &&
             core->framers[direction].candidate.uses_plan) ||
            (core->framers[direction].rescan.count != 0 &&
             core->framers[direction].rescan.uses_plan) ||
            core->injections[direction].state == 2) {
            return COFFEE_CONTROL_ERR_BUSY;
        }
    }
    /* Raw/manual sessions preempt startup; the private service role coexists
     * only while its owners leave pump and valve authority to startup. */
    if (!service_session) coffee_control_startup_prime_preempt(core);
    memset(&core->banks, 0, sizeof(core->banks));
    core->active_bank = 0;
    memset(core->owners, 0, sizeof(core->owners));
    memset(core->service_descriptors, 0, sizeof(core->service_descriptors));
    memset(core->service_descriptor_set, 0,
           sizeof(core->service_descriptor_set));
    memset(core->validated_frames, 0, sizeof(core->validated_frames));
    core->service_generation = 0;
    core->service_mode = false;
    memset(&core->consumed_ids, 0, sizeof(core->consumed_ids));
    core->consumed_id_count = 0;
    memset(&core->injections, 0, sizeof(core->injections));
    memset(&core->adopted_generation, 0, sizeof(core->adopted_generation));
    memset(&core->expiry_service_delay_us, 0,
           sizeof(core->expiry_service_delay_us));
    memset(&core->session_descriptors, 0, sizeof(core->session_descriptors));
    memset(&core->session_descriptor_set, 0,
           sizeof(core->session_descriptor_set));
    memset(&core->observations, 0, sizeof(core->observations));
    core->observation_head = 0;
    core->observation_count = 0;
    core->observation_sequence = 0;
    core->observation_lost = 0;
    core->frame_sequence = 0;
    core->executor_faults = 0;
    memset(&core->session, 0, sizeof(core->session));
    core->session.active = true;
    core->session.service_session = service_session;
    core->session.run_generation = run_generation;
    core->session.lease_expires_us = now_us + (uint64_t)lease_ms * 1000U;
    memcpy(core->session.session_id, session_id, strlen(session_id) + 1U);
    memcpy(core->session.runtime_id, runtime_id, strlen(runtime_id) + 1U);
    memcpy(core->session.profile_revision, profile_revision,
           strlen(profile_revision) + 1U);
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_open(
    coffee_control_core_t *core, const char *session_id,
    const char *runtime_id, const char *profile_revision,
    uint32_t run_generation, uint64_t now_us, uint32_t lease_ms) {
    return coffee_control_open_with_role(core, session_id, runtime_id,
        profile_revision, run_generation, now_us, lease_ms, false);
}
