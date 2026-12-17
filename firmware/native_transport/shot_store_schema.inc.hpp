bool text_fits(const char *value, size_t capacity, bool allow_empty = false) {
    if (value == nullptr) return false;
    size_t length = strnlen(value, capacity);
    if (length >= capacity || (!allow_empty && length == 0)) return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char character = static_cast<unsigned char>(value[i]);
        if (character < 0x20 || character == 0x7f) return false;
    }
    return true;
}

bool valid_entity_id(const char *id) {
    if (!text_fits(id, COFFEE_SHOT_ID_BYTES)) return false;
    for (const unsigned char *p =
             reinterpret_cast<const unsigned char *>(id); *p != 0; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
              *p == '-' || *p == '_')) return false;
    }
    return true;
}

void bind_text(const Statement &statement, int index, const char *value) {
    statement.bind_text(index, value, -1, SQLITE_TRANSIENT);
}
