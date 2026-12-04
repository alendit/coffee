static bool read_bytes(const uint8_t *bytes, size_t length, size_t *offset,
                       void *destination, size_t count) {
    if (*offset > length || count > length - *offset) return false;
    memcpy(destination, bytes + *offset, count);
    *offset += count;
    return true;
}

static bool read_u8(const uint8_t *bytes, size_t length, size_t *offset,
                    uint8_t *value) {
    return read_bytes(bytes, length, offset, value, 1);
}

static bool read_u32_le(const uint8_t *bytes, size_t length, size_t *offset,
                        uint32_t *value) {
    uint8_t raw[4];
    if (!read_bytes(bytes, length, offset, raw, sizeof(raw))) return false;
    *value = (uint32_t)raw[0] | ((uint32_t)raw[1] << 8) |
        ((uint32_t)raw[2] << 16) | ((uint32_t)raw[3] << 24);
    return true;
}

static bool read_descriptor(const uint8_t *bytes, size_t length,
                            size_t *offset,
                            coffee_control_descriptor_t *descriptor) {
    memset(descriptor, 0, sizeof(*descriptor));
    if (!read_u8(bytes, length, offset, &descriptor->length) ||
        !read_u8(bytes, length, offset, &descriptor->header) ||
        !read_u8(bytes, length, offset, &descriptor->checksum_start) ||
        !read_u8(bytes, length, offset, &descriptor->checksum_end) ||
        !read_u8(bytes, length, offset, &descriptor->checksum_offset) ||
        !read_u8(bytes, length, offset, &descriptor->checksum_mask) ||
        !read_u32_le(bytes, length, offset, &descriptor->hold_us) ||
        descriptor->length < 2 ||
        descriptor->length > COFFEE_CONTROL_MAX_FRAME_BYTES ||
        !read_bytes(bytes, length, offset, descriptor->editable_mask,
                    descriptor->length)) {
        return false;
    }
    return coffee_control_validate_descriptor(descriptor);
}

bool coffee_control_decode_plan(const uint8_t *bytes, size_t length,
                                coffee_control_plan_t *plan) {
    static const uint8_t magic[] = {'C', 'C', 'P', '1'};
    if (bytes == NULL || plan == NULL || length < sizeof(magic) ||
        length > COFFEE_CONTROL_PLAN_WIRE_MAX_BYTES ||
        memcmp(bytes, magic, sizeof(magic)) != 0) {
        return false;
    }
    memset(plan, 0, sizeof(*plan));
    size_t offset = sizeof(magic);
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        uint8_t enabled = 0;
        if (!read_u8(bytes, length, &offset, &enabled) || enabled > 1) {
            return false;
        }
        plan->enabled[direction] = enabled != 0;
        if (enabled == 0) continue;
        coffee_control_descriptor_t *descriptor =
            &plan->descriptors[direction];
        if (!read_u8(bytes, length, &offset, &descriptor->length) ||
            !read_u8(bytes, length, &offset, &descriptor->header) ||
            !read_u8(bytes, length, &offset, &descriptor->checksum_start) ||
            !read_u8(bytes, length, &offset, &descriptor->checksum_end) ||
            !read_u8(bytes, length, &offset, &descriptor->checksum_offset) ||
            !read_u8(bytes, length, &offset, &descriptor->checksum_mask) ||
            !read_u32_le(bytes, length, &offset, &descriptor->hold_us) ||
            !coffee_control_validate_descriptor(descriptor) ||
            !read_bytes(bytes, length, &offset, descriptor->editable_mask,
                        descriptor->length)) {
            return false;
        }
        uint8_t count = 0;
        if (!read_u8(bytes, length, &offset, &count) ||
            count > COFFEE_CONTROL_MAX_RULES) return false;
        plan->rule_count[direction] = count;
        for (unsigned r = 0; r < count; r++) {
            coffee_control_rule_t *rule = &plan->rules[direction][r];
            uint8_t action = 0;
            if (!read_u32_le(bytes, length, &offset, &rule->id) ||
                !read_u8(bytes, length, &offset, &action) ||
                !read_u8(bytes, length, &offset, &rule->max_applications) ||
                !read_bytes(bytes, length, &offset, rule->match_mask,
                            descriptor->length) ||
                !read_bytes(bytes, length, &offset, rule->match_value,
                            descriptor->length)) {
                return false;
            }
            rule->direction = (coffee_direction_t)direction;
            rule->action = (coffee_control_action_t)action;
            if (action == COFFEE_CONTROL_ACTION_PATCH) {
                if (!read_bytes(bytes, length, &offset, rule->edit_mask,
                                descriptor->length) ||
                    !read_bytes(bytes, length, &offset, rule->edit_value,
                                descriptor->length)) return false;
            } else if (action == COFFEE_CONTROL_ACTION_REPLACE) {
                if (!read_bytes(bytes, length, &offset, rule->replacement,
                                descriptor->length)) return false;
            }
        }
    }
    return offset == length && plan_validate(plan);
}

bool coffee_control_decode_service_request(
    const uint8_t *bytes, size_t length,
    coffee_control_service_request_t *request) {
    static const uint8_t magic[] = {'C', 'S', 'G', '1'};
    if (bytes == NULL || request == NULL || length < 9 ||
        length > COFFEE_CONTROL_SERVICE_WIRE_MAX_BYTES ||
        memcmp(bytes, magic, sizeof(magic)) != 0) {
        return false;
    }
    memset(request, 0, sizeof(*request));
    size_t offset = sizeof(magic);
    uint8_t operation = 0;
    if (!read_u8(bytes, length, &offset, &operation) ||
        operation < COFFEE_CONTROL_SERVICE_CLAIM ||
        operation > COFFEE_CONTROL_SERVICE_RELEASE ||
        !read_u32_le(bytes, length, &offset, &request->owner_id) ||
        request->owner_id == 0) {
        return false;
    }
    request->operation = (coffee_control_service_operation_t)operation;
    if (request->operation == COFFEE_CONTROL_SERVICE_CLAIM) {
        if (!read_u32_le(bytes, length, &offset, &request->lease_ms)) {
            return false;
        }
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             direction++) {
            uint8_t enabled = 0;
            if (!read_u8(bytes, length, &offset, &enabled) || enabled > 1) {
                return false;
            }
            request->enabled[direction] = enabled != 0;
            if (!request->enabled[direction]) continue;
            if (!read_descriptor(bytes, length, &offset,
                    &request->descriptors[direction]) ||
                !read_bytes(bytes, length, &offset,
                    request->masks[direction],
                    request->descriptors[direction].length)) {
                return false;
            }
        }
    } else if (request->operation == COFFEE_CONTROL_SERVICE_PROGRAM) {
        uint8_t flags = 0;
        if (!read_u8(bytes, length, &offset, &request->direction) ||
            request->direction >= COFFEE_TRANSPORT_PORTS ||
            !read_u32_le(bytes, length, &offset, &request->after_frames) ||
            !read_u8(bytes, length, &offset, &flags) || (flags & 0xf8U) != 0 ||
            !read_u8(bytes, length, &offset, &request->step_count) ||
            request->step_count == 0 ||
            request->step_count > COFFEE_CONTROL_MAX_PROGRAM_STEPS ||
            !read_descriptor(bytes, length, &offset,
                &request->descriptors[request->direction])) {
            return false;
        }
        request->enabled[request->direction] = true;
        request->repeat = (flags & 0x01U) != 0;
        request->hold = (flags & 0x02U) != 0;
        request->auto_stop =
            (flags & COFFEE_CONTROL_PROGRAM_FLAG_AUTO_STOP) != 0;
        for (unsigned step = 0; step < request->step_count; step++) {
            if (!read_u32_le(bytes, length, &offset,
                    &request->steps[step].duration_frames) ||
                !read_bytes(bytes, length, &offset,
                    request->steps[step].values,
                    request->descriptors[request->direction].length)) {
                return false;
            }
        }
        if (request->auto_stop) {
            uint8_t shot_id_length = 0;
            if (!read_u32_le(bytes, length, &offset,
                    &request->auto_stop_run_generation) ||
                request->auto_stop_run_generation == 0 ||
                !read_u32_le(bytes, length, &offset,
                    &request->auto_stop_lifecycle_epoch) ||
                request->auto_stop_lifecycle_epoch == 0 ||
                !read_u8(bytes, length, &offset, &shot_id_length) ||
                shot_id_length == 0 ||
                shot_id_length >= COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES ||
                !read_bytes(bytes, length, &offset,
                    (uint8_t *)request->auto_stop_shot_id,
                    shot_id_length)) {
                return false;
            }
            for (uint8_t index = 0; index < shot_id_length; index++) {
                const unsigned char value =
                    (unsigned char)request->auto_stop_shot_id[index];
                if (value < 0x21U || value > 0x7eU) return false;
            }
            request->auto_stop_shot_id[shot_id_length] = '\0';
        }
    } else if (request->operation == COFFEE_CONTROL_SERVICE_RENEW) {
        if (!read_u32_le(bytes, length, &offset, &request->lease_ms)) {
            return false;
        }
    }
    return offset == length;
}
