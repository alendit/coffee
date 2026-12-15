coffee_control_result_t coffee_control_close(coffee_control_core_t *core,
                                               const char *session_id) {
    if (core == NULL || session_id == NULL) return COFFEE_CONTROL_ERR_INVALID;
    if (!core->session.active ||
        !identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    revoke_session(core, false);
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        coffee_control_injection_t *injection = &core->injections[direction];
        if (injection->pending) {
            injection->pending = false;
            injection->state = 4;
            injection->error = 2;
        }
    }
    return COFFEE_CONTROL_OK;
}

static int consumed_id_index(const coffee_control_consumed_id_t *entries,
                             uint8_t count, coffee_direction_t direction,
                             uint32_t rule_id) {
    for (unsigned i = 0; i < count; i++) {
        if (entries[i].used && entries[i].direction == direction &&
            entries[i].rule_id == rule_id) return (int)i;
    }
    return -1;
}

static bool prepare_consumed_ids(
    coffee_control_consumed_id_t entries[COFFEE_CONTROL_RULE_ID_HISTORY],
    uint8_t *count, coffee_control_plan_t *plan) {
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        for (unsigned i = 0; i < plan->rule_count[direction]; i++) {
            coffee_control_rule_t *rule = &plan->rules[direction][i];
            int index = consumed_id_index(entries, *count,
                (coffee_direction_t)direction, rule->id);
            if (index < 0 && rule->max_applications != 0) {
                if (*count >= COFFEE_CONTROL_RULE_ID_HISTORY) return false;
                index = (int)(*count);
                entries[index].used = true;
                entries[index].direction = (uint8_t)direction;
                entries[index].rule_id = rule->id;
                entries[index].applied_count = 0;
                (*count)++;
            }
            rule->applied_count = index >= 0 ? entries[index].applied_count : 0;
        }
    }
    return true;
}

static void record_rule_consumption(coffee_control_core_t *core,
                                    coffee_direction_t direction,
                                    const coffee_control_rule_t *rule) {
    if (rule->max_applications == 0) return;
    int index = consumed_id_index(core->consumed_ids,
        core->consumed_id_count, direction, rule->id);
    if (index < 0) return;
    if (rule->applied_count > core->consumed_ids[index].applied_count) {
        core->consumed_ids[index].applied_count = rule->applied_count;
    }
    uint8_t consumed = core->consumed_ids[index].applied_count;
    for (unsigned bank = 0; bank < 2; bank++) {
        coffee_control_plan_t *plan = &core->banks[bank].plan;
        for (unsigned i = 0; i < plan->rule_count[direction]; i++) {
            coffee_control_rule_t *other = &plan->rules[direction][i];
            if (other->id == rule->id && other->applied_count < consumed) {
                other->applied_count = consumed;
            }
        }
    }
}

coffee_control_result_t coffee_control_publish(
    coffee_control_core_t *core, const char *session_id,
    const coffee_control_plan_t *plan, uint32_t expected_generation,
    uint64_t now_us, uint32_t *generation_out) {
    if (core == NULL || plan == NULL || session_id == NULL ||
        !coffee_control_validate_plan(plan)) {
        return COFFEE_CONTROL_ERR_INVALID;
    }
    if (!identity_equal(session_id, core->session.session_id)) {
        return COFFEE_CONTROL_ERR_SESSION;
    }
    if (!session_live(core, now_us)) return COFFEE_CONTROL_ERR_EXPIRED;
    steam_water_expire_if_due(core, now_us);
    if (core->service_mode || core->session.service_session)
        return COFFEE_CONTROL_ERR_BUSY;
    const coffee_control_plan_t *current =
        &core->banks[core->active_bank].plan;
    if (expected_generation != current->generation) {
        return COFFEE_CONTROL_ERR_GENERATION;
    }
    if (core->steam_water.active &&
        steam_water_plan_conflict(plan, core->steam_water.masks))
        return COFFEE_CONTROL_ERR_CONFLICT;
    if (preinfusion_plan_conflict(&core->preinfusion, plan))
        return COFFEE_CONTROL_ERR_CONFLICT;
    if (core->steam_water.active) {
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             ++direction) {
            if (plan->enabled[direction] &&
                !descriptor_equal(&plan->descriptors[direction],
                    &core->steam_water.descriptors[direction]))
                return COFFEE_CONTROL_ERR_CONFLICT;
        }
    }
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (!plan->enabled[direction]) continue;
        if (core->session_descriptor_set[direction] &&
            !descriptor_equal(&core->session_descriptors[direction],
                              &plan->descriptors[direction])) {
            return COFFEE_CONTROL_ERR_PROFILE;
        }
    }
    uint8_t next_bank = (uint8_t)(1U - core->active_bank);
    if (core->banks[next_bank].references != 0) {
        return COFFEE_CONTROL_ERR_BUSY;
    }
    /* Stage into the unreferenced inactive bank; a plan exceeds the 5 KiB
     * default MicroPython workspace-thread stack when kept as a local. */
    coffee_control_plan_t *next = &core->banks[next_bank].plan;
    *next = *plan;
    next->generation = current->generation + 1U;
    if (next->generation == 0) return COFFEE_CONTROL_ERR_CAPACITY;
    coffee_control_consumed_id_t consumed[COFFEE_CONTROL_RULE_ID_HISTORY];
    memcpy(consumed, core->consumed_ids, sizeof(consumed));
    uint8_t consumed_count = core->consumed_id_count;
    if (!prepare_consumed_ids(consumed, &consumed_count, next)) {
        return COFFEE_CONTROL_ERR_CAPACITY;
    }
    memcpy(core->consumed_ids, consumed, sizeof(consumed));
    core->consumed_id_count = consumed_count;
    core->active_bank = next_bank;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (next->enabled[direction] &&
            !core->session_descriptor_set[direction]) {
            core->session_descriptors[direction] =
                next->descriptors[direction];
            core->session_descriptor_set[direction] = true;
        }
    }
    if (generation_out != NULL) *generation_out = next->generation;
    return COFFEE_CONTROL_OK;
}
