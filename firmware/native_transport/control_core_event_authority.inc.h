static bool steam_water_authorize_candidate(
    coffee_control_core_t *core, coffee_control_event_t *event,
    uint64_t now_us) {
    if (event->steam_water_generation == 0) return true;
    if (event->output_length != event->length || event->length < 3U)
        return true;
    /* Authorization runs again at the TX boundary. Undo only this owner's
     * previous contribution before rechecking its current lease and hold. */
    const unsigned offset = event->direction == COFFEE_DIR_GICAR_TO_LCC ? 1U : 2U;
    const uint8_t mask = event->direction == COFFEE_DIR_GICAR_TO_LCC ? 0x20U : 0x30U;
    event->output[offset] = (uint8_t)((event->output[offset] & (uint8_t)~mask) |
                                     (event->original[offset] & mask));
    const bool current = core->steam_water.active &&
        core->steam_water.generation == event->steam_water_generation &&
        now_us < core->steam_water.lease_expires_us &&
        now_us >= event->frame_ready_us && event->frame_ready_us != 0 &&
        now_us - event->frame_ready_us <= COFFEE_CONTROL_STEAM_WATER_LEASE_US;
    if (current && event->direction == COFFEE_DIR_GICAR_TO_LCC) {
        event->output[1] &= (uint8_t)~0x20U;
    } else if (current && event->direction == COFFEE_DIR_LCC_TO_GICAR &&
        core->steam_water.water_held &&
        now_us >= core->steam_water.water_rx_us &&
        now_us - core->steam_water.water_rx_us <= COFFEE_CONTROL_STEAM_WATER_LEASE_US) {
        event->output[2] = (uint8_t)((event->output[2] | 0x10U) &
                                     (uint8_t)~0x20U);
    }
    event->output[event->descriptor.checksum_offset] =
        checksum(&event->descriptor, event->output);
    if (!coffee_control_validate_frame(&event->descriptor, event->output,
                                       event->output_length)) {
        core->executor_faults++;
        memcpy(event->output, event->original, event->length);
        event->output_length = event->length;
        event->action = COFFEE_CONTROL_ACTION_PASS;
        core->steam_water.water_held = false;
        return true;
    }
    event->action = memcmp(event->output, event->original, event->length) == 0 ?
        COFFEE_CONTROL_ACTION_PASS : COFFEE_CONTROL_ACTION_PATCH;
    return true;
}

static bool preinfusion_path_owner_authorized(
    const coffee_control_core_t *core, const coffee_control_event_t *event) {
    if (core == NULL || event == NULL || !event->service_action ||
        core->preinfusion.path_owner_id == 0) return false;
    const coffee_direction_t direction = COFFEE_DIR_LCC_TO_GICAR;
    for (uint8_t i = 0; i < event->service_owner_count; ++i) {
        if (event->service_owner_ids[i] != core->preinfusion.path_owner_id)
            continue;
        int owner_index = service_owner_index(core,
            core->preinfusion.path_owner_id);
        if (owner_index < 0) continue;
        const coffee_control_owner_t *owner = &core->owners[owner_index];
        if (owner->active && owner->enabled[direction] &&
            (owner->masks[direction][2] & 0x30U) == 0x30U)
            return true;
    }
    return false;
}

static bool preinfusion_authorize_event(
    coffee_control_core_t *core, coffee_control_event_t *event) {
    if (!event->preinfusion_frame || event->length < 3U) return true;
    coffee_control_preinfusion_t *preinfusion = &core->preinfusion;
    const bool state_current = preinfusion->generation ==
        event->preinfusion_generation &&
        strcmp(preinfusion->shot_id,
               event->preinfusion_shot_id) == 0 &&
        ((event->direction == COFFEE_DIR_LCC_TO_GICAR &&
          preinfusion->active) ||
         (event->direction == COFFEE_DIR_GICAR_TO_LCC &&
          preinfusion->stop_pending));
    if (event->direction == COFFEE_DIR_LCC_TO_GICAR) {
        if (!coffee_control_validate_frame(
                &event->descriptor, event->original,
                event->length)) return true;
        const uint8_t original_path = event->original[2] & 0x30U;
        const bool native_path_authorized =
            preinfusion_path_owner_authorized(core, event);
        const uint8_t base_path = native_path_authorized ?
            (event->output[2] & 0x30U) : original_path;
        // The native path owner may deliberately leave LCC's original frame
        // idle while it commands pump and valve. Preserve that authorized
        // owner output as the base for the bloom overlay. Its later path-off
        // program is authoritative and latches preinfusion closed.
        event->output[2] = (uint8_t)((event->output[2] &
            (uint8_t)~0x30U) | base_path);
        if (base_path == 0) {
            if (state_current &&
                (preinfusion->original_path_seen || preinfusion->stop_pending) &&
                (preinfusion->active || preinfusion->stop_pending)) {
                preinfusion->active = false;
                preinfusion->stop_latched = true;
                preinfusion->stop_pending = false;
            }
            event->output[2] &= (uint8_t)~0x30U;
            event->output_length = event->length;
        } else if (state_current) {
            preinfusion->original_path_seen = true;
            const uint8_t desired_path =
                (preinfusion->pump_enabled ? 0x10U : 0U) | 0x20U;
            event->output[2] = (uint8_t)((event->output[2] &
                (uint8_t)~0x30U) | desired_path);
        }
    } else if (event->direction == COFFEE_DIR_GICAR_TO_LCC) {
        if (!coffee_control_validate_frame(
                &event->descriptor, event->original,
                event->length)) return true;
        event->output[1] = (uint8_t)((event->output[1] &
            (uint8_t)~0x08U) | (event->original[1] & 0x08U));
        if (state_current && preinfusion->stop_pending) {
            if (event->preinfusion_stop && preinfusion->stop_attempted) {
                event->output[1] |= 0x08U;
            } else {
                if (preinfusion->stop_attempted) {
                    event->preinfusion_stop = false;
                } else if (coffee_builtin_signal_extract(
                        COFFEE_BUILTIN_SIGNAL_BREW_BUTTON,
                        event->original) != 0) {
                    // An existing physical pulse already supplies the stop edge.
                    preinfusion->stop_attempted = true;
                    preinfusion->stop_pending = false;
                    event->preinfusion_stop = false;
                } else {
                    preinfusion->stop_attempted = true;
                    event->preinfusion_stop = true;
                    event->output[1] |= 0x08U;
                }
            }
        } else {
            event->preinfusion_stop = false;
        }
    } else {
        return true;
    }
    event->output[event->descriptor.checksum_offset] =
        checksum(&event->descriptor, event->output);
    if (!coffee_control_validate_frame(&event->descriptor, event->output,
                                       event->length)) {
        core->executor_faults++;
        memcpy(event->output, event->original, event->length);
        event->output_length = event->length;
        event->action = COFFEE_CONTROL_ACTION_PASS;
        return true;
    }
    event->output_length = event->length;
    event->action = memcmp(event->output, event->original, event->length) == 0 ?
        COFFEE_CONTROL_ACTION_PASS : COFFEE_CONTROL_ACTION_PATCH;
    return true;
}

bool coffee_control_authorize_event(coffee_control_core_t *core,
                                    coffee_control_event_t *event,
                                    uint64_t now_us) {
    if (core == NULL || event == NULL || !event->ready) return false;
    if (event->startup_prime_off) {
        const bool allowed =
            core->startup_prime.safe_off_pending &&
            core->startup_prime.safe_off_generation ==
                event->startup_prime_generation;
        if (!allowed) {
            event->output_length = 0;
            event->dropped = true;
            return false;
        }
        memcpy(event->output, core->startup_prime.safe_off_frame,
               event->length);
        event->output_length = event->length;
        return coffee_control_validate_frame(&event->descriptor,
            event->output, event->output_length);
    }
    if (event->injection) {
        if (session_live(core, now_us) &&
            identity_equal(event->session_id, core->session.session_id)) {
            return true;
        }
        coffee_control_finish_injection(core,
            (coffee_direction_t)event->direction, event->request_id, 0,
            false, true);
        event->output_length = 0;
        return false;
    }
    if (event->service_action) {
        bool session_ok = session_live(core, now_us) &&
            identity_equal(event->session_id, core->session.session_id);
        const bool preserve_plan = session_ok && event->rule_id != 0 &&
            event->action != COFFEE_CONTROL_ACTION_PASS &&
            event->output_length == event->length;
        uint8_t plan_output[COFFEE_CONTROL_MAX_FRAME_BYTES] = {0};
        if (preserve_plan)
            memcpy(plan_output, event->output, event->length);
        coffee_control_pending_service_t *pending =
            &core->pending_service[event->direction];
        memcpy(event->output, event->original, event->length);
        if (preserve_plan)
            memcpy(event->output, plan_output, event->length);
        event->service_owner_count = 0;
        event->startup_prime = false;
        bool applied = false;
        if (event->service_action && session_ok && pending->valid &&
            pending->frame_id == event->frame_id) {
            for (unsigned owner = 0; owner < pending->count; owner++) {
                const coffee_control_contribution_t *contribution =
                    &pending->contributions[owner];
                if (!service_contribution_live(core,
                        (coffee_direction_t)event->direction,
                        contribution, now_us)) continue;
                if (event->service_owner_count < COFFEE_CONTROL_MAX_OWNERS) {
                    event->service_owner_ids[event->service_owner_count++] =
                        contribution->owner_id;
                }
                service_apply_contribution(core, event, contribution, now_us);
                applied = true;
            }
        }
        if (event->service_action && pending->valid &&
            pending->frame_id == event->frame_id && pending->startup_prime &&
            coffee_control_startup_prime_current(core,
                pending->startup_prime_generation, now_us) &&
            event->direction == COFFEE_DIR_LCC_TO_GICAR &&
            event->length >= 3U) {
            const uint8_t value = pending->startup_prime_on ?
                COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK : 0U;
            event->output[2] = (uint8_t)(
                (event->output[2] & (uint8_t)~(
                    COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
                    COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK)) | value);
            event->startup_prime = true;
            event->startup_prime_generation =
                pending->startup_prime_generation;
            applied = true;
        }
        event->output[event->descriptor.checksum_offset] =
            checksum(&event->descriptor, event->output);
        if (!coffee_control_validate_frame(&event->descriptor,
                                            event->output, event->length)) {
            core->executor_faults++;
            memcpy(event->output, event->original, event->length);
            applied = false;
        }
        event->output_length = event->length;
        event->action = applied ? COFFEE_CONTROL_ACTION_PATCH :
            COFFEE_CONTROL_ACTION_PASS;
        if (event->steam_water_generation != 0 &&
            !steam_water_authorize_candidate(core, event, now_us))
            return false;
        return event->preinfusion_frame ?
            preinfusion_authorize_event(core, event) : true;
    }
    if (event->steam_water_generation != 0) {
        if (event->action != COFFEE_CONTROL_ACTION_PASS &&
            !(session_live(core, now_us) &&
              identity_equal(event->session_id, core->session.session_id))) {
            event->action = COFFEE_CONTROL_ACTION_PASS;
            event->dropped = false;
            event->output_length = event->length;
            memcpy(event->output, event->original, event->length);
        }
        if (!steam_water_authorize_candidate(core, event, now_us))
            return false;
        return event->preinfusion_frame ?
            preinfusion_authorize_event(core, event) : true;
    }
    if (event->action == COFFEE_CONTROL_ACTION_PASS)
        return event->preinfusion_frame ?
            preinfusion_authorize_event(core, event) : true;
    if (session_live(core, now_us) &&
        identity_equal(event->session_id, core->session.session_id))
        return event->preinfusion_frame ?
            preinfusion_authorize_event(core, event) : true;
    event->action = COFFEE_CONTROL_ACTION_PASS;
    event->dropped = false;
    event->output_length = event->length;
    memcpy(event->output, event->original, event->length);
    if (event->preinfusion_frame) {
        (void)preinfusion_authorize_event(core, event);
        return true;
    }
    return false;
}

void coffee_control_complete_event(coffee_control_core_t *core,
                                   const coffee_control_event_t *event) {
    if (core == NULL || event == NULL ||
        !valid_direction((coffee_direction_t)event->direction)) return;
    if (event->startup_prime_off) {
        if (event->tx_succeeded && core->startup_prime.safe_off_pending &&
            core->startup_prime.safe_off_generation ==
                event->startup_prime_generation) {
            core->startup_prime.safe_off_pending = false;
            core->startup_prime.last_forwarded_valid = false;
            core->startup_prime.last_forwarded_length = 0;
        }
        return;
    }
    if (event->startup_prime && event->tx_succeeded &&
        core->startup_prime.generation == event->startup_prime_generation &&
        event->direction == COFFEE_DIR_LCC_TO_GICAR &&
        event->output_length >= 3U &&
        event->output_length <= COFFEE_CONTROL_MAX_FRAME_BYTES) {
        memcpy(core->startup_prime.last_forwarded, event->output,
               event->output_length);
        core->startup_prime.last_forwarded_length = event->output_length;
        core->startup_prime.last_forwarded_valid = true;
        if (!core->startup_prime.active)
            (void)startup_prime_queue_safe_off(core,
                event->startup_prime_generation, event->output,
                event->output_length);
    } else if (event->tx_succeeded &&
        event->direction == COFFEE_DIR_LCC_TO_GICAR &&
        core->startup_prime.safe_off_pending &&
        event->frame_id >= core->startup_prime.safe_off_after_frame_id &&
        event->output_length == event->length &&
        coffee_control_validate_frame(&event->descriptor, event->output,
                                      event->output_length)) {
        core->startup_prime.safe_off_pending = false;
        core->startup_prime.last_forwarded_valid = false;
        core->startup_prime.last_forwarded_length = 0;
    }
    coffee_control_pending_service_t *pending =
        &core->pending_service[event->direction];
    if (pending->valid && pending->frame_id == event->frame_id) {
        memset(pending, 0, sizeof(*pending));
    }
}

coffee_control_result_t coffee_control_poll(
    coffee_control_core_t *core, uint8_t limit, coffee_control_poll_t *poll) {
    if (core == NULL || poll == NULL || limit > COFFEE_CONTROL_POLL_MAX) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    memset(poll, 0, sizeof(*poll));
    poll->lost = core->observation_lost;
    while (poll->count < limit && core->observation_count != 0) {
        poll->records[poll->count++] =
            core->observations[core->observation_head];
        core->observation_head = (uint8_t)((core->observation_head + 1U) %
            COFFEE_CONTROL_OBSERVATION_CAPACITY);
        core->observation_count--;
    }
    return COFFEE_CONTROL_OK;
}

uint32_t coffee_control_generation(const coffee_control_core_t *core) {
    if (core == NULL) return 0;
    return core->banks[core->active_bank].plan.generation;
}
