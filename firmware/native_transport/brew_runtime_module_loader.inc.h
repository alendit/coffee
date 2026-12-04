static void *loader_open(void *context, const char *path) {
    (void)context;
    (void)path;
    return coffee_native_module_open(&s_module_input);
}

static void *loader_symbol(void *context, void *handle, const char *name) {
    (void)context;
    return coffee_native_module_symbol(handle, name);
}

static int loader_close(void *context, void *handle) {
    (void)context;
    return coffee_native_module_close(handle);
}

static void *loader_allocate(void *context, size_t bytes) {
    (void)context;
    return heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void loader_deallocate(void *context, void *memory) {
    (void)context;
    heap_caps_free(memory);
}

static void digest_hex(const uint8_t digest[32], char output[65]) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    output[64] = '\0';
}

static bool loader_preflight(void *context, const char *path,
                             char *reason, size_t reason_capacity) {
    (void)context;
    if (!coffee_native_module_read(&s_module_input,
            path[0] == '/' ? NULL : path, path[0] == '/' ? path : NULL,
            reason, reason_capacity)) return false;
    bool valid = coffee_brew_elf_validate(s_module_input.bytes,
        s_module_input.length, EM_XTENSA, true, reason, reason_capacity);
    uint8_t digest[32];
    if (valid && mbedtls_sha256(s_module_input.bytes,
                               s_module_input.length, digest, 0) != 0) {
        valid = false;
        coffee_text_copy(reason, reason_capacity, "module_hash_failed");
    }
    if (valid) {
        digest_hex(digest, s_candidate_identity);
        s_candidate_from_sd = s_module_input.from_sd;
    } else {
        coffee_native_module_release(&s_module_input);
    }
    return valid;
}

static bool fresh_inputs(const coffee_brew_input_t *input, const char **reason) {
    coffee_brew_input_safety_t safety = coffee_brew_input_safety(input);
    *reason = coffee_brew_input_safety_name(safety);
    return safety == COFFEE_BREW_INPUT_SAFE;
}

static bool timer_idle(uint8_t timer_state) {
    return coffee_brew_timer_is_idle(timer_state);
}
