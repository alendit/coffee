static void event_raw(coffee_control_event_t *event,
                      coffee_direction_t direction,
                      const uint8_t *bytes, uint8_t length,
                      uint64_t rx_us) {
    memset(event, 0, sizeof(*event));
    event->ready = true;
    event->direction = (uint8_t)direction;
    event->length = length;
    event->output_length = length;
    event->action = COFFEE_CONTROL_ACTION_PASS;
    event->rx_us = rx_us;
    memcpy(event->original, bytes, length);
    memcpy(event->output, bytes, length);
}

static void release_candidate_pin(coffee_control_core_t *core,
                                  coffee_control_candidate_t *candidate) {
    if (candidate->pinned && candidate->uses_plan &&
        core->banks[candidate->plan_bank].references != 0) {
        core->banks[candidate->plan_bank].references--;
    }
    candidate->pinned = false;
    candidate->uses_plan = false;
}

static bool observation_push(coffee_control_core_t *core,
                             const coffee_control_event_t *event) {
    core->observation_sequence++;
    if (core->observation_count >= COFFEE_CONTROL_OBSERVATION_CAPACITY) {
        core->observation_lost++;
        return false;
    }
    uint8_t index = (uint8_t)((core->observation_head +
        core->observation_count) % COFFEE_CONTROL_OBSERVATION_CAPACITY);
    coffee_control_observation_t *observation = &core->observations[index];
    memset(observation, 0, sizeof(*observation));
    observation->sequence = core->observation_sequence;
    observation->frame_id = event->frame_id;
    observation->generation = event->generation;
    observation->rule_id = event->rule_id;
    observation->direction = event->direction;
    observation->action = event->action;
    observation->length = event->length;
    observation->rx_us = event->rx_us;
    memcpy(observation->original, event->original, event->length);
    core->observation_count++;
    return true;
}

static coffee_control_rule_t *choose_rule(
    coffee_control_core_t *core, coffee_control_plan_t *plan,
    coffee_direction_t direction,
    const uint8_t *frame, uint8_t length, uint8_t *index_out) {
    for (unsigned i = 0; i < plan->rule_count[direction]; i++) {
        coffee_control_rule_t *rule = &plan->rules[direction][i];
        if (!rule_matches(rule, frame, length)) continue;
        if (rule->max_applications != 0 &&
            rule->applied_count >= rule->max_applications) {
            continue;
        }
        if (rule->max_applications != 0) {
            rule->applied_count++;
            record_rule_consumption(core, direction, rule);
        }
        if (index_out != NULL) *index_out = (uint8_t)i;
        return rule;
    }
    return NULL;
}

static void service_advance_program(coffee_control_program_t *program) {
    if (!program->active || program->hold ||
        program->kind != COFFEE_CONTROL_PROGRAM_SEQUENCE) return;
    coffee_control_sequence_t *sequence = &program->data.sequence;
    if (sequence->frames_remaining > 1U) {
        sequence->frames_remaining--;
        return;
    }
    if (sequence->step_index + 1U < sequence->step_count) {
        sequence->step_index++;
        sequence->frames_remaining =
            sequence->steps[sequence->step_index].duration_frames;
        return;
    }
    if (program->repeat) {
        sequence->step_index = 0;
        sequence->frames_remaining = sequence->steps[0].duration_frames;
        return;
    }
    program->active = false;
}

static void service_snapshot_candidate(coffee_control_core_t *core,
                                       coffee_direction_t direction,
                                       const coffee_control_descriptor_t *descriptor,
                                       uint32_t candidate_sequence,
                                       uint64_t now_us) {
    coffee_control_pending_service_t *pending =
        &core->pending_service[direction];
    memset(pending, 0, sizeof(*pending));
    service_expire_owners(core, now_us);
    for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; i++) {
        coffee_control_owner_t *owner = &core->owners[i];
        if (!owner->active || !owner->enabled[direction] ||
            !descriptor_equal(&owner->descriptors[direction],
                              descriptor)) continue;
        coffee_control_program_t *program = &owner->programs[direction];
        if (!program->active ||
            candidate_sequence < program->first_candidate_sequence ||
            program->frames_to_skip != 0) continue;
        if (pending->count >= COFFEE_CONTROL_MAX_OWNERS) {
            core->executor_faults++;
            return;
        }
        coffee_control_contribution_t *contribution =
            &pending->contributions[pending->count++];
        contribution->owner_id = owner->owner_id;
        contribution->owner_token = owner->token;
        contribution->cancel_generation =
            owner->cancel_generation[direction];
        contribution->program_generation = program->generation;
        memcpy(contribution->masks, owner->masks[direction],
               COFFEE_CONTROL_MAX_FRAME_BYTES);
        if (program->kind == COFFEE_CONTROL_PROGRAM_SEQUENCE) {
            memcpy(contribution->values,
                program->data.sequence.steps[
                    program->data.sequence.step_index].values,
                COFFEE_CONTROL_MAX_FRAME_BYTES);
        } else if (program->kind == COFFEE_CONTROL_PROGRAM_WINDOW) {
            const coffee_control_window_t *window = &program->data.window;
            bool window_on = now_us >= window->origin_us &&
                (window->on_us == window->period_us ||
                 (window->on_us != 0 &&
                  (now_us - window->origin_us) % window->period_us <
                      window->on_us));
            if (window_on) {
                contribution->values[window->value_offset] =
                    window->on_value;
            }
        } else {
            pending->count--;
            core->executor_faults++;
        }
    }
    if (direction == COFFEE_DIR_LCC_TO_GICAR &&
        core->startup_prime.active &&
        candidate_sequence >= core->startup_prime.first_candidate_sequence &&
        descriptor_equal(&core->startup_prime.descriptor, descriptor)) {
        pending->startup_prime = true;
        pending->startup_prime_generation = core->startup_prime.generation;
        pending->startup_prime_on =
            core->startup_prime.programmed &&
            now_us >= core->startup_prime.pulse_started_us &&
            now_us < core->startup_prime.lease_expires_us;
    }
}

static bool service_contribution_live(coffee_control_core_t *core,
                                      coffee_direction_t direction,
                                      const coffee_control_contribution_t *contribution,
                                      uint64_t now_us) {
    int index = service_owner_index(core, contribution->owner_id);
    if (index < 0) return false;
    const coffee_control_owner_t *owner = &core->owners[index];
    return now_us < owner->lease_expires_us &&
        owner->token == contribution->owner_token &&
        owner->cancel_generation[direction] ==
            contribution->cancel_generation;
}

static void service_apply_contribution(
        const coffee_control_core_t *core, coffee_control_event_t *event,
        const coffee_control_contribution_t *contribution, uint64_t now_us) {
    const uint8_t brew = 0x08U;
    const uint8_t water = 0x20U;
    bool withhold_water = event->direction == COFFEE_DIR_GICAR_TO_LCC &&
        contribution->owner_id == COFFEE_BREW_BUTTON_OWNER_ID &&
        (contribution->values[1] & brew) == 0 &&
        (event->original[1] & (brew | water)) == (brew | water);
    if (withhold_water) {
        // Keep the chord together until telemetry can qualify and replay it.
        // Leave any separately owned Water bit to its owner.
        for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; ++i) {
            const coffee_control_owner_t *owner = &core->owners[i];
            if (owner->active && now_us < owner->lease_expires_us &&
                owner->enabled[COFFEE_DIR_GICAR_TO_LCC] &&
                (owner->masks[COFFEE_DIR_GICAR_TO_LCC][1] & water) != 0) {
                withhold_water = false;
                break;
            }
        }
    }
    for (unsigned offset = 0; offset < event->length; ++offset) {
        const uint8_t mask = contribution->masks[offset];
        event->output[offset] = (uint8_t)(
            (event->output[offset] & (uint8_t)~mask) |
            (contribution->values[offset] & mask));
    }
    if (withhold_water) event->output[1] &= (uint8_t)~water;
}

static void service_apply_frame(coffee_control_core_t *core,
                                coffee_direction_t direction,
                                coffee_control_event_t *event,
                                uint64_t now_us) {
    coffee_control_pending_service_t *pending =
        &core->pending_service[direction];
    pending->frame_id = event->frame_id;
    service_expire_owners(core, now_us);
    core->validated_frames[direction]++;
    for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; i++) {
        coffee_control_owner_t *owner = &core->owners[i];
        coffee_control_program_t *program = &owner->programs[direction];
        if (owner->active && owner->enabled[direction] && program->active &&
            core->framers[direction].candidate.sequence >=
                program->first_candidate_sequence &&
            program->frames_to_skip != 0) {
            program->frames_to_skip--;
        }
    }
    for (unsigned i = 0; i < pending->count; i++) {
        coffee_control_contribution_t *contribution =
            &pending->contributions[i];
        if (!service_contribution_live(core, direction, contribution, now_us)) {
            continue;
        }
        service_apply_contribution(core, event, contribution, now_us);
        if (event->service_owner_count < COFFEE_CONTROL_MAX_OWNERS) {
            event->service_owner_ids[event->service_owner_count++] =
                contribution->owner_id;
        }
        int owner_index = service_owner_index(core, contribution->owner_id);
        if (owner_index >= 0 &&
            core->owners[owner_index].token == contribution->owner_token) {
            coffee_control_program_t *program =
                &core->owners[owner_index].programs[direction];
            if (program->active &&
                program->generation == contribution->program_generation) {
                service_advance_program(program);
            }
        }
        event->service_action = true;
    }
    if (direction == COFFEE_DIR_LCC_TO_GICAR && pending->startup_prime &&
        coffee_control_startup_prime_current(core,
            pending->startup_prime_generation, now_us) && event->length >= 3U) {
        uint8_t value = pending->startup_prime_on ?
            COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK : 0U;
        event->output[2] = (uint8_t)(
            (event->output[2] & (uint8_t)~(
                COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
                COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK)) | value);
        event->startup_prime = true;
        event->startup_prime_generation = pending->startup_prime_generation;
        event->service_action = true;
    }
    pending->valid = pending->count != 0 ||
        (pending->startup_prime && event->startup_prime);
    if (event->service_action) {
        event->action = COFFEE_CONTROL_ACTION_PATCH;
        event->output[event->descriptor.checksum_offset] =
            checksum(&event->descriptor, event->output);
    }
}

static void startup_prime_observe_input(coffee_control_core_t *core,
                                        coffee_direction_t direction,
                                        const uint8_t *frame, uint8_t length,
                                        uint64_t now_us) {
    if (core == NULL || frame == NULL ||
        (!core->startup_prime.active &&
         !core->startup_prime.safe_off_pending)) return;
    if (direction == COFFEE_DIR_LCC_TO_GICAR &&
        coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                      frame, length)) {
        const bool pump = coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, frame) != 0;
        const bool valve = coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, frame) != 0;
        if (pump || valve || core->startup_prime.safe_off_pending) {
            coffee_control_startup_prime_preempt(core);
            return;
        }
        if (core->startup_prime.active) {
            const uint64_t deadline = core->startup_prime.programmed ?
                core->startup_prime.lease_expires_us :
                core->startup_prime.setup_deadline_us;
            if (now_us >= deadline) {
                (void)coffee_control_startup_prime_release(core,
                    core->startup_prime.generation, now_us, false);
            }
        }
    } else if (direction == COFFEE_DIR_GICAR_TO_LCC &&
        coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                                      frame, length)) {
        const bool brew = coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, frame) != 0;
        const bool steam = coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON, frame) != 0;
        const bool hot_water = coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON, frame) != 0;
        if (brew || steam || hot_water) {
            if (core->startup_prime.active) {
                (void)coffee_control_startup_prime_release(core,
                    core->startup_prime.generation, now_us, true);
            } else {
                coffee_control_startup_prime_preempt(core);
            }
        }
    }
}

static bool finish_candidate(coffee_control_core_t *core,
                             coffee_direction_t direction,
                             coffee_control_event_t *event) {
    coffee_control_framer_t *framer = &core->framers[direction];
    coffee_control_candidate_t *candidate = &framer->candidate;
    coffee_control_plan_t *plan = candidate->uses_plan ?
        &core->banks[candidate->plan_bank].plan : NULL;
    const coffee_control_descriptor_t *descriptor = &candidate->descriptor;
    uint8_t length = candidate->count;
    if (!coffee_control_validate_frame(descriptor, candidate->bytes, length)) {
        framer->malformed++;
        event_raw(event, direction, candidate->bytes, 1,
                  candidate->times[0]);
        framer->rescan.count = (uint8_t)(length - 1U);
        framer->rescan.index = 0;
        framer->rescan.uses_plan = candidate->uses_plan;
        for (unsigned i = 1; i < length; i++) {
            framer->rescan.bytes[i - 1U] = candidate->bytes[i];
            framer->rescan.times[i - 1U] = candidate->times[i];
        }
        release_candidate_pin(core, candidate);
        memset(&core->pending_service[direction], 0,
               sizeof(core->pending_service[direction]));
        memset(candidate, 0, sizeof(*candidate));
        return true;
    }

    memset(event, 0, sizeof(*event));
    event->ready = true;
    event->control_action = true;
    event->direction = (uint8_t)direction;
    event->length = length;
    event->output_length = length;
    event->action = COFFEE_CONTROL_ACTION_PASS;
    event->rx_us = candidate->times[0];
    event->frame_ready_us = candidate->times[length - 1U];
    if (event->rx_us != 0) event->timing_flags |= COFFEE_TIMING_RX;
    if (event->frame_ready_us != 0) {
        event->timing_flags |= COFFEE_TIMING_FRAME_READY;
    }
    event->frame_id = ++core->frame_sequence;
    event->generation = plan != NULL ? plan->generation :
        candidate->service_generation;
    event->descriptor = *descriptor;
    if (candidate->uses_preinfusion &&
        (core->preinfusion.active || core->preinfusion.stop_pending) &&
        core->preinfusion.generation ==
            candidate->preinfusion_generation) {
        event->preinfusion_frame = true;
        event->preinfusion_generation =
            candidate->preinfusion_generation;
        memcpy(event->preinfusion_shot_id, core->preinfusion.shot_id,
               sizeof(event->preinfusion_shot_id));
    }
    if (core->session.active) {
        memcpy(event->session_id, core->session.session_id,
               sizeof(event->session_id));
    }
    memcpy(event->original, candidate->bytes, length);
    memcpy(event->output, candidate->bytes, length);
    if (candidate->uses_steam_water) {
        event->steam_water_generation =
            candidate->steam_water_generation;
        if (core->steam_water.active &&
            core->steam_water.generation ==
                candidate->steam_water_generation &&
            event->frame_ready_us < core->steam_water.lease_expires_us) {
            if (direction == COFFEE_DIR_GICAR_TO_LCC) {
                const bool pressed = coffee_builtin_signal_extract(
                    COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON,
                    event->original) != 0;
                core->steam_water.water_held = pressed;
                core->steam_water.water_rx_us = event->frame_ready_us;
            } else if (core->steam_water.water_held &&
                (event->frame_ready_us < core->steam_water.water_rx_us ||
                 event->frame_ready_us - core->steam_water.water_rx_us >
                    COFFEE_CONTROL_STEAM_WATER_LEASE_US)) {
                core->steam_water.water_held = false;
            }
        }
    }
    startup_prime_observe_input(core, direction, event->original, length,
                                event->frame_ready_us);
    coffee_control_rule_t *rule = plan == NULL ? NULL : choose_rule(
        core, plan, direction, candidate->bytes, length, NULL);
    if (rule != NULL) {
        event->rule_id = rule->id;
        event->action = (uint8_t)rule->action;
        framer->matches++;
        if (rule->action == COFFEE_CONTROL_ACTION_DROP) {
            event->dropped = true;
            event->output_length = 0;
            framer->drops++;
        } else if (rule->action == COFFEE_CONTROL_ACTION_REPLACE) {
            memcpy(event->output, rule->replacement, length);
            framer->edits++;
        } else if (rule->action == COFFEE_CONTROL_ACTION_PATCH) {
            for (unsigned i = 0; i < length; i++) {
                event->output[i] = (uint8_t)(
                    (event->output[i] & (uint8_t)~rule->edit_mask[i]) |
                    (rule->edit_value[i] & rule->edit_mask[i]));
            }
            event->output[descriptor->checksum_offset] = checksum(
                descriptor, event->output);
            if (!coffee_control_validate_frame(
                    descriptor, event->output, length)) {
                core->executor_faults++;
                revoke_session(core, false);
                event->action = COFFEE_CONTROL_ACTION_PASS;
                event->rule_id = 0;
                memcpy(event->output, event->original, length);
                event->output_length = length;
            } else {
                framer->edits++;
            }
        }
    }
    service_apply_frame(core, direction, event,
                        candidate->times[length - 1U]);
    if (!event->dropped && event->output_length == length) {
        event->output[descriptor->checksum_offset] =
            checksum(descriptor, event->output);
        if (!coffee_control_validate_frame(descriptor, event->output, length)) {
            core->executor_faults++;
            memcpy(event->output, event->original, length);
            event->output_length = length;
            event->service_action = false;
            core->pending_service[direction].valid = false;
            event->action = COFFEE_CONTROL_ACTION_PASS;
            if (plan != NULL) revoke_session(core, false);
        } else if (event->action == COFFEE_CONTROL_ACTION_PATCH) {
            framer->edits++;
        }
    }
    observation_push(core, event);
    release_candidate_pin(core, candidate);
    memset(candidate, 0, sizeof(*candidate));
    return true;
}

static bool process_byte(coffee_control_core_t *core,
                         coffee_direction_t direction, uint8_t byte,
                         uint64_t now_us, coffee_control_event_t *event) {
    coffee_control_framer_t *framer = &core->framers[direction];
    coffee_control_candidate_t *candidate = &framer->candidate;
    if (!candidate->pinned) {
        coffee_control_plan_bank_t *bank = &core->banks[core->active_bank];
        coffee_control_plan_t *plan = &bank->plan;
        bool live = session_live(core, now_us);
        service_expire_owners(core, now_us);
        const coffee_control_descriptor_t *descriptor = NULL;
        bool uses_steam_water = false;
        bool uses_plan = live && plan->enabled[direction];
        if (uses_plan) {
            descriptor = &plan->descriptors[direction];
        } else {
            descriptor = service_descriptor_for_header(
                core, direction, byte);
            if (descriptor == NULL &&
                direction == COFFEE_DIR_LCC_TO_GICAR &&
                (core->startup_prime.active ||
                 core->startup_prime.safe_off_pending) &&
                byte == core->startup_prime.descriptor.header) {
                descriptor = &core->startup_prime.descriptor;
            } else if (descriptor == NULL &&
                coffee_control_startup_prime_observes_direction(
                    core, direction) &&
                byte == core->startup_prime.gicar_descriptor.header) {
                descriptor = &core->startup_prime.gicar_descriptor;
            }
        }
        if (core->steam_water.active &&
            now_us < core->steam_water.lease_expires_us &&
            byte == core->steam_water.descriptors[direction].header) {
            const coffee_control_descriptor_t *steam_descriptor =
                &core->steam_water.descriptors[direction];
            if (descriptor == NULL) {
                descriptor = steam_descriptor;
                uses_steam_water = true;
            } else if (descriptor_equal(descriptor, steam_descriptor)) {
                uses_steam_water = true;
            }
        }
        if (descriptor == NULL && core->preinfusion.enabled[direction] &&
            (core->preinfusion.active ||
             (direction == COFFEE_DIR_GICAR_TO_LCC &&
              core->preinfusion.stop_pending &&
              !core->preinfusion.stop_attempted)) &&
            byte == core->preinfusion.descriptors[direction].header) {
            descriptor = &core->preinfusion.descriptors[direction];
        } else if (descriptor != NULL && core->preinfusion.active &&
            core->preinfusion.enabled[direction] &&
            descriptor_equal(descriptor,
                &core->preinfusion.descriptors[direction])) {
            descriptor = &core->preinfusion.descriptors[direction];
        }
        if (descriptor == NULL || byte != descriptor->header) {
            event_raw(event, direction, &byte, 1, now_us);
            return true;
        }
        candidate->pinned = true;
        candidate->uses_plan = uses_plan;
        candidate->uses_steam_water = uses_steam_water;
        candidate->uses_preinfusion = core->preinfusion.enabled[direction] &&
            (core->preinfusion.active ||
             (direction == COFFEE_DIR_GICAR_TO_LCC &&
              core->preinfusion.stop_pending &&
              !core->preinfusion.stop_attempted)) &&
            descriptor_equal(descriptor,
                &core->preinfusion.descriptors[direction]);
        candidate->steam_water_generation = uses_steam_water ?
            core->steam_water.generation : 0U;
        candidate->preinfusion_generation = candidate->uses_preinfusion ?
            core->preinfusion.generation : 0U;
        candidate->service_generation = core->service_generation;
        if (core->candidate_sequence[direction] != UINT32_MAX) {
            core->candidate_sequence[direction]++;
        }
        candidate->sequence = core->candidate_sequence[direction];
        candidate->descriptor = *descriptor;
        service_snapshot_candidate(core, direction, descriptor,
                                   candidate->sequence, now_us);
        if (uses_plan) {
            candidate->plan_bank = core->active_bank;
            bank->references++;
            core->adopted_generation[direction] = plan->generation;
        }
        candidate->deadline_us = now_us + descriptor->hold_us;
    }
    if (candidate->count >= COFFEE_CONTROL_MAX_FRAME_BYTES) {
        release_candidate_pin(core, candidate);
        memset(&core->pending_service[direction], 0,
               sizeof(core->pending_service[direction]));
        memset(candidate, 0, sizeof(*candidate));
        core->executor_faults++;
        event_raw(event, direction, &byte, 1, now_us);
        return true;
    }
    candidate->bytes[candidate->count] = byte;
    candidate->times[candidate->count] = now_us;
    candidate->count++;
    if (candidate->count < candidate->descriptor.length) return false;
    return finish_candidate(core, direction, event);
}

bool coffee_control_service_direction(coffee_control_core_t *core,
                                      coffee_direction_t direction,
                                      uint64_t now_us,
                                      coffee_control_event_t *event) {
    if (core == NULL || event == NULL || !valid_direction(direction)) {
        return false;
    }
    if (direction == COFFEE_DIR_LCC_TO_GICAR) {
        if (core->startup_prime.active &&
            startup_prime_has_manual_owner(core, now_us)) {
            coffee_control_startup_prime_preempt(core);
        } else if (core->startup_prime.active) {
            const uint64_t deadline = core->startup_prime.programmed ?
                core->startup_prime.lease_expires_us :
                core->startup_prime.setup_deadline_us;
            if (now_us >= deadline) {
                (void)coffee_control_startup_prime_release(core,
                    core->startup_prime.generation, now_us, true);
            }
        }
        const bool lcc_candidate_pinned =
            core->framers[COFFEE_DIR_LCC_TO_GICAR].candidate.pinned;
        if (core->startup_prime.safe_off_pending &&
            !lcc_candidate_pinned) {
            coffee_control_startup_prime_t *prime =
                &core->startup_prime;
            memset(event, 0, sizeof(*event));
            event->ready = true;
            event->control_action = true;
            event->service_action = true;
            event->startup_prime = true;
            event->startup_prime_off = true;
            event->startup_prime_generation = prime->safe_off_generation;
            event->direction = (uint8_t)direction;
            event->length = prime->descriptor.length;
            event->output_length = prime->descriptor.length;
            event->action = COFFEE_CONTROL_ACTION_PATCH;
            if (++core->frame_sequence == 0) ++core->frame_sequence;
            event->frame_id = core->frame_sequence;
            event->generation = core->service_generation;
            event->descriptor = prime->descriptor;
            event->rx_us = now_us;
            event->frame_ready_us = now_us;
            memcpy(event->original, prime->last_forwarded,
                   event->length);
            memcpy(event->output, prime->safe_off_frame,
                   event->output_length);
            return true;
        }
    }
    coffee_control_framer_t *framer = &core->framers[direction];
    coffee_control_candidate_t *candidate = &framer->candidate;
    bool live = session_live(core, now_us);
    coffee_control_injection_t *injection = &core->injections[direction];
    if (injection->pending && (!live || now_us >= injection->deadline_us)) {
        injection->pending = false;
        injection->state = 4;
        injection->error = live ? 3 : 2;
    }
    if (candidate->pinned &&
        ((candidate->uses_plan && !live) ||
         now_us >= candidate->deadline_us)) {
        bool expired_plan = candidate->uses_plan && !live;
        event_raw(event, direction, candidate->bytes, candidate->count,
                  candidate->times[0]);
        if (now_us >= candidate->deadline_us) {
            framer->hold_expired++;
            uint64_t delay = now_us - candidate->deadline_us;
            if (delay > core->expiry_service_delay_us[direction]) {
                core->expiry_service_delay_us[direction] = delay;
            }
        }
        release_candidate_pin(core, candidate);
        memset(&core->pending_service[direction], 0,
               sizeof(core->pending_service[direction]));
        memset(candidate, 0, sizeof(*candidate));
        if (expired_plan) {
            framer->rescan.count = 0;
            framer->rescan.index = 0;
        }
        return true;
    }
    if (!live && framer->rescan.uses_plan && framer->rescan.count != 0) {
        uint8_t count = (uint8_t)(framer->rescan.count - framer->rescan.index);
        event_raw(event, direction,
                  &framer->rescan.bytes[framer->rescan.index], count,
                  framer->rescan.times[framer->rescan.index]);
        framer->rescan.count = 0;
        framer->rescan.index = 0;
        return true;
    }
    return false;
}

bool coffee_control_feed_byte(coffee_control_core_t *core,
                              coffee_direction_t direction, uint8_t byte,
                              uint64_t now_us, coffee_control_event_t *event,
                              bool *input_consumed) {
    if (core == NULL || event == NULL || input_consumed == NULL ||
        !valid_direction(direction)) {
        return false;
    }
    *input_consumed = false;
    memset(event, 0, sizeof(*event));
    coffee_control_framer_t *framer = &core->framers[direction];
    const bool startup_lcc_frame_pending =
        direction == COFFEE_DIR_LCC_TO_GICAR &&
        (core->startup_prime.active ||
         core->startup_prime.safe_off_pending) &&
        (framer->candidate.pinned ||
         byte == core->startup_prime.descriptor.header);
    if (!startup_lcc_frame_pending &&
        coffee_control_service_direction(core, direction, now_us, event)) {
        return true;
    }
    while (framer->rescan.index < framer->rescan.count) {
        uint8_t next = framer->rescan.bytes[framer->rescan.index];
        uint64_t time = framer->rescan.times[framer->rescan.index];
        framer->rescan.index++;
        if (framer->rescan.index >= framer->rescan.count) {
            framer->rescan.index = 0;
            framer->rescan.count = 0;
        }
        if (process_byte(core, direction, next, time, event)) return true;
        if (framer->rescan.count == 0) break;
    }
    *input_consumed = true;
    return process_byte(core, direction, byte, now_us, event);
}
