static bool valid_direction(coffee_direction_t direction) {
    return direction == COFFEE_DIR_LCC_TO_GICAR ||
        direction == COFFEE_DIR_GICAR_TO_LCC;
}

static size_t bounded_length(const char *value, size_t capacity) {
    if (value == NULL) return capacity;
    size_t length = 0;
    while (length < capacity && value[length] != '\0') length++;
    return length;
}

static bool identity_valid(const char *value, size_t capacity) {
    size_t length = bounded_length(value, capacity);
    return length != 0 && length < capacity;
}

static bool identity_equal(const char *left, const char *right) {
    if (left == NULL || right == NULL) return false;
    return strcmp(left, right) == 0;
}

static bool descriptor_equal(const coffee_control_descriptor_t *left,
                             const coffee_control_descriptor_t *right) {
    return left->length == right->length && left->header == right->header &&
        left->checksum_start == right->checksum_start &&
        left->checksum_end == right->checksum_end &&
        left->checksum_offset == right->checksum_offset &&
        left->checksum_mask == right->checksum_mask &&
        left->hold_us == right->hold_us &&
        memcmp(left->editable_mask, right->editable_mask,
               sizeof(left->editable_mask)) == 0;
}

static int service_owner_index(const coffee_control_core_t *core,
                               uint32_t owner_id) {
    for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; i++) {
        if (core->owners[i].active && core->owners[i].owner_id == owner_id) {
            return (int)i;
        }
    }
    return -1;
}

static void service_rebuild_descriptors(coffee_control_core_t *core) {
    memset(core->service_descriptors, 0, sizeof(core->service_descriptors));
    memset(core->service_descriptor_set, 0,
           sizeof(core->service_descriptor_set));
    for (unsigned owner = 0; owner < COFFEE_CONTROL_MAX_OWNERS; owner++) {
        const coffee_control_owner_t *entry = &core->owners[owner];
        if (!entry->active) continue;
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             direction++) {
            if (entry->enabled[direction] &&
                !core->service_descriptor_set[direction]) {
                core->service_descriptors[direction] =
                    entry->descriptors[direction];
                core->service_descriptor_set[direction] = true;
            }
        }
    }
}

static const coffee_control_descriptor_t *service_descriptor_for_header(
    const coffee_control_core_t *core, coffee_direction_t direction,
    uint8_t header) {
    const coffee_control_descriptor_t *selected = NULL;
    for (unsigned owner = 0; owner < COFFEE_CONTROL_MAX_OWNERS; owner++) {
        const coffee_control_owner_t *entry = &core->owners[owner];
        if (!entry->active || !entry->enabled[direction] ||
            entry->descriptors[direction].header != header) continue;
        if (selected != NULL &&
            !descriptor_equal(selected, &entry->descriptors[direction])) {
            return NULL;
        }
        selected = &entry->descriptors[direction];
    }
    return selected;
}

static bool steam_water_descriptor_from_builtin(
    coffee_builtin_frame_id_t id, coffee_control_descriptor_t *descriptor) {
    const coffee_builtin_frame_descriptor_t *builtin =
        coffee_builtin_frame_descriptor(id);
    if (builtin == NULL || descriptor == NULL) return false;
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

static bool steam_water_plan_conflict(
    const coffee_control_plan_t *plan,
    const uint8_t masks[COFFEE_TRANSPORT_PORTS]
                  [COFFEE_CONTROL_MAX_FRAME_BYTES]) {
    if (plan == NULL) return true;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (!plan->enabled[direction]) continue;
        for (unsigned rule_index = 0;
             rule_index < plan->rule_count[direction]; ++rule_index) {
            const coffee_control_rule_t *rule =
                &plan->rules[direction][rule_index];
            if (rule->action == COFFEE_CONTROL_ACTION_REPLACE ||
                rule->action == COFFEE_CONTROL_ACTION_DROP) return true;
            if (rule->action == COFFEE_CONTROL_ACTION_PATCH) {
                for (unsigned offset = 0; offset <
                        COFFEE_CONTROL_MAX_FRAME_BYTES; ++offset) {
                    if ((rule->edit_mask[offset] & masks[direction][offset]) != 0)
                        return true;
                }
            }
        }
    }
    return false;
}

static bool steam_water_owner_conflict(
    const coffee_control_core_t *core,
    const uint8_t masks[COFFEE_TRANSPORT_PORTS]
                  [COFFEE_CONTROL_MAX_FRAME_BYTES]) {
    const coffee_control_plan_t *plan =
        &core->banks[core->active_bank].plan;
    if (core->session.active && steam_water_plan_conflict(plan, masks))
        return true;
    for (unsigned owner_index = 0; owner_index < COFFEE_CONTROL_MAX_OWNERS;
         ++owner_index) {
        const coffee_control_owner_t *owner = &core->owners[owner_index];
        if (!owner->active) continue;
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             ++direction) {
            if (!owner->enabled[direction]) continue;
            for (unsigned offset = 0; offset <
                    COFFEE_CONTROL_MAX_FRAME_BYTES; ++offset) {
                if ((owner->masks[direction][offset] &
                     masks[direction][offset]) != 0) return true;
            }
        }
    }
    if ((core->startup_prime.active ||
         core->startup_prime.safe_off_pending) &&
        (masks[COFFEE_DIR_LCC_TO_GICAR][2] &
         (COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
          COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK)) != 0) return true;
    return false;
}

static bool preinfusion_owner_conflict(
    const coffee_control_core_t *core,
    const uint8_t masks[COFFEE_TRANSPORT_PORTS]
                  [COFFEE_CONTROL_MAX_FRAME_BYTES],
    uint32_t request_owner_id) {
    const coffee_control_plan_t *plan =
        &core->banks[core->active_bank].plan;
    if (core->session.active && steam_water_plan_conflict(plan, masks))
        return true;
    for (unsigned owner_index = 0; owner_index < COFFEE_CONTROL_MAX_OWNERS;
         ++owner_index) {
        const coffee_control_owner_t *owner = &core->owners[owner_index];
        if (!owner->active) continue;
        if (owner->owner_id == request_owner_id) continue;
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             ++direction) {
            if (!owner->enabled[direction]) continue;
            for (unsigned offset = 0; offset <
                    COFFEE_CONTROL_MAX_FRAME_BYTES; ++offset) {
                if ((owner->masks[direction][offset] &
                     masks[direction][offset]) != 0) return true;
            }
        }
    }
    return (core->startup_prime.active ||
            core->startup_prime.safe_off_pending) &&
        (masks[COFFEE_DIR_LCC_TO_GICAR][2] &
         (COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK |
          COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK)) != 0;
}

static void preinfusion_signal_masks(
    const coffee_control_preinfusion_t *preinfusion,
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
            [COFFEE_CONTROL_MAX_FRAME_BYTES]) {
    memset(masks, 0, COFFEE_TRANSPORT_PORTS *
        COFFEE_CONTROL_MAX_FRAME_BYTES);
    if (preinfusion == NULL) return;
    if (preinfusion->active)
        masks[COFFEE_DIR_LCC_TO_GICAR][2] = 0x30U;
    if (preinfusion->stop_pending && !preinfusion->stop_attempted)
        masks[COFFEE_DIR_GICAR_TO_LCC][1] = 0x08U;
}

static bool preinfusion_masks_conflict(
    const coffee_control_preinfusion_t *preinfusion,
    const uint8_t masks[COFFEE_TRANSPORT_PORTS]
                  [COFFEE_CONTROL_MAX_FRAME_BYTES]) {
    uint8_t owned[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    preinfusion_signal_masks(preinfusion, owned);
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         ++direction) {
        for (unsigned offset = 0; offset < COFFEE_CONTROL_MAX_FRAME_BYTES;
             ++offset) {
            if ((owned[direction][offset] & masks[direction][offset]) != 0)
                return true;
        }
    }
    return false;
}

static bool preinfusion_plan_conflict(
    const coffee_control_preinfusion_t *preinfusion,
    const coffee_control_plan_t *plan) {
    if (preinfusion == NULL || plan == NULL) return true;
    if (!preinfusion->active && !preinfusion->stop_pending) return false;
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    preinfusion_signal_masks(preinfusion, masks);
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         ++direction) {
        if (!plan->enabled[direction]) continue;
        for (unsigned rule_index = 0;
             rule_index < plan->rule_count[direction]; ++rule_index) {
            const coffee_control_rule_t *rule =
                &plan->rules[direction][rule_index];
            if (rule->action == COFFEE_CONTROL_ACTION_REPLACE ||
                rule->action == COFFEE_CONTROL_ACTION_DROP) return true;
            if (rule->action == COFFEE_CONTROL_ACTION_PATCH) {
                for (unsigned offset = 0;
                     offset < COFFEE_CONTROL_MAX_FRAME_BYTES; ++offset) {
                    if ((rule->edit_mask[offset] & masks[direction][offset]) != 0)
                        return true;
                }
            }
        }
    }
    return false;
}
