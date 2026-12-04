static uint8_t checksum(const coffee_control_descriptor_t *descriptor,
                        const uint8_t *frame) {
    return coffee_protocol_checksum(frame, descriptor->checksum_start,
                                    descriptor->checksum_end,
                                    descriptor->checksum_mask);
}

static coffee_builtin_frame_id_t builtin_descriptor_id(
    const coffee_control_descriptor_t *descriptor) {
    for (unsigned index = 0; index < COFFEE_BUILTIN_FRAME_COUNT; ++index) {
        const coffee_builtin_frame_id_t id =
            (coffee_builtin_frame_id_t)index;
        const coffee_builtin_frame_descriptor_t *builtin =
            coffee_builtin_frame_descriptor(id);
        if (builtin->length == descriptor->length &&
            builtin->header == descriptor->header &&
            builtin->checksum_start == descriptor->checksum_start &&
            builtin->checksum_end == descriptor->checksum_end &&
            builtin->checksum_offset == descriptor->checksum_offset &&
            builtin->checksum_mask == descriptor->checksum_mask &&
            builtin->hold_us == descriptor->hold_us &&
            memcmp(builtin->editable_mask, descriptor->editable_mask,
                   descriptor->length) == 0) {
            return id;
        }
    }
    return COFFEE_BUILTIN_FRAME_ID_COUNT;
}

bool coffee_control_validate_descriptor(
    const coffee_control_descriptor_t *descriptor) {
    if (descriptor == NULL || descriptor->length < 2 ||
        descriptor->length > COFFEE_CONTROL_MAX_FRAME_BYTES ||
        descriptor->header == 0 || descriptor->checksum_mask == 0 ||
        descriptor->checksum_start > descriptor->checksum_end ||
        descriptor->checksum_end >= descriptor->length ||
        descriptor->checksum_offset >= descriptor->length ||
        descriptor->checksum_offset == 0 ||
        (descriptor->checksum_offset >= descriptor->checksum_start &&
         descriptor->checksum_offset <= descriptor->checksum_end) ||
        descriptor->hold_us < COFFEE_CONTROL_MIN_HOLD_US ||
        descriptor->hold_us > COFFEE_CONTROL_MAX_HOLD_US) {
        return false;
    }
    for (unsigned i = 0; i < descriptor->length; i++) {
        if (i == 0 || i == descriptor->checksum_offset) {
            if (descriptor->editable_mask[i] != 0) return false;
        }
    }
    for (unsigned i = descriptor->length;
         i < COFFEE_CONTROL_MAX_FRAME_BYTES; i++) {
        if (descriptor->editable_mask[i] != 0) return false;
    }
    return true;
}

bool coffee_control_validate_frame(
    const coffee_control_descriptor_t *descriptor,
    const uint8_t *frame, size_t length) {
    if (!coffee_control_validate_descriptor(descriptor)) {
        return false;
    }
    const coffee_builtin_frame_id_t builtin =
        builtin_descriptor_id(descriptor);
    if (builtin != COFFEE_BUILTIN_FRAME_ID_COUNT) {
        return coffee_builtin_frame_validate(builtin, frame, length);
    }
    return coffee_protocol_frame_valid(
        frame, length, descriptor->length, descriptor->header,
        descriptor->checksum_start, descriptor->checksum_end,
        descriptor->checksum_offset, descriptor->checksum_mask, NULL);
}

static bool rule_matches(const coffee_control_rule_t *rule,
                         const uint8_t *frame, uint8_t length) {
    for (unsigned i = 0; i < length; i++) {
        if ((frame[i] & rule->match_mask[i]) != rule->match_value[i]) {
            return false;
        }
    }
    return true;
}

static bool plan_validate(const coffee_control_plan_t *plan) {
    if (plan == NULL) return false;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (plan->rule_count[direction] > COFFEE_CONTROL_MAX_RULES) {
            return false;
        }
        if (!plan->enabled[direction]) {
            if (plan->rule_count[direction] != 0) return false;
            continue;
        }
        const coffee_control_descriptor_t *descriptor =
            &plan->descriptors[direction];
        if (!coffee_control_validate_descriptor(descriptor)) return false;
        for (unsigned r = 0; r < plan->rule_count[direction]; r++) {
            const coffee_control_rule_t *rule = &plan->rules[direction][r];
            if (rule->id == 0 || rule->direction != direction ||
                rule->applied_count != 0 ||
                rule->action < COFFEE_CONTROL_ACTION_PASS ||
                rule->action > COFFEE_CONTROL_ACTION_DROP) {
                return false;
            }
            for (unsigned previous = 0; previous < r; previous++) {
                if (plan->rules[direction][previous].id == rule->id) {
                    return false;
                }
            }
            for (unsigned i = 0; i < descriptor->length; i++) {
                if ((rule->match_value[i] &
                     (uint8_t)~rule->match_mask[i]) != 0 ||
                    (rule->edit_value[i] &
                     (uint8_t)~rule->edit_mask[i]) != 0) {
                    return false;
                }
            }
            for (unsigned i = descriptor->length;
                 i < COFFEE_CONTROL_MAX_FRAME_BYTES; i++) {
                if (rule->match_mask[i] != 0 || rule->match_value[i] != 0 ||
                    rule->edit_mask[i] != 0 || rule->edit_value[i] != 0 ||
                    rule->replacement[i] != 0) {
                    return false;
                }
            }
            if (rule->action == COFFEE_CONTROL_ACTION_PATCH) {
                for (unsigned i = 0; i < descriptor->length; i++) {
                    if ((rule->edit_mask[i] &
                         (uint8_t)~descriptor->editable_mask[i]) != 0) {
                        return false;
                    }
                }
                for (unsigned i = 0; i < COFFEE_CONTROL_MAX_FRAME_BYTES; i++) {
                    if (rule->replacement[i] != 0) return false;
                }
            } else if (rule->action == COFFEE_CONTROL_ACTION_REPLACE) {
                for (unsigned i = 0; i < descriptor->length; i++) {
                    if (rule->edit_mask[i] != 0 || rule->edit_value[i] != 0) {
                        return false;
                    }
                }
                if (!coffee_control_validate_frame(
                        descriptor, rule->replacement, descriptor->length)) {
                    return false;
                }
            } else {
                for (unsigned i = 0; i < descriptor->length; i++) {
                    if (rule->edit_mask[i] != 0 || rule->edit_value[i] != 0 ||
                        rule->replacement[i] != 0) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}
