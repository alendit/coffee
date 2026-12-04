

size_t encode_flow_debug_page(const coffee_pump_flow_debug_page_t &page,
        const char *shot_id, uint32_t offset, char *output, size_t capacity,
        uint32_t *next_offset, bool *eof) {
    if (shot_id == nullptr || output == nullptr || capacity == 0 ||
        next_offset == nullptr || eof == nullptr || page.count > 4U)
        return 0;
    size_t used = 0;
    int written = snprintf(output, capacity,
        "{\"shot_id\":\"%s\",\"offset\":%u,\"next_offset\":%u,\"eof\":%s,\"records\":[",
        shot_id, static_cast<unsigned>(offset),
        static_cast<unsigned>(page.next_offset), page.eof ? "true" : "false");
    if (written < 0 || static_cast<size_t>(written) >= capacity) return 0;
    used = static_cast<size_t>(written);
    *next_offset = page.next_offset;
    *eof = page.eof != 0;
    for (uint16_t index = 0; index < page.count; ++index) {
        const coffee_pump_flow_debug_page_record_t &record =
            page.records[index];
        if (record.payload_length == 0 || record.payload_length >
                COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX) return 0;
        written = snprintf(output + used, capacity - used,
            "%s{\"sequence\":%llu,\"at_us\":%llu,\"kind\":%u,\"version\":%u,\"payload_hex\":\"",
            index == 0 ? "" : ",",
            static_cast<unsigned long long>(record.sequence),
            static_cast<unsigned long long>(record.at_us),
            static_cast<unsigned>(record.kind),
            static_cast<unsigned>(record.format_version));
        if (written < 0 || static_cast<size_t>(written) >= capacity - used)
            return 0;
        used += static_cast<size_t>(written);
        for (uint16_t byte = 0; byte < record.payload_length; ++byte) {
            written = snprintf(output + used, capacity - used, "%02x",
                record.payload[byte]);
            if (written != 2 || static_cast<size_t>(written) >= capacity - used)
                return 0;
            used += 2U;
        }
        written = snprintf(output + used, capacity - used, "\"}");
        if (written != 2 || static_cast<size_t>(written) >= capacity - used)
            return 0;
        used += 2U;
    }
    written = snprintf(output + used, capacity - used, "]}");
    if (written < 0 || static_cast<size_t>(written) >= capacity - used)
        return 0;
    return used + static_cast<size_t>(written);
}