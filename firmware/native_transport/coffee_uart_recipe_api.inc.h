static void shot_copy_text(char *destination, size_t capacity,
                           mp_obj_t object, const char *field) {
    if (!mp_obj_is_str(object)) {
        mp_raise_ValueError(MP_ERROR_TEXT("shot recipe text fields must be strings"));
    }
    size_t length = 0;
    const char *value = mp_obj_str_get_data(object, &length);
    if (length == 0 || length >= capacity) {
        mp_raise_ValueError(MP_ERROR_TEXT("shot recipe text field is too long"));
    }
    for (size_t i = 0; i < length; ++i) {
        const unsigned char character = (unsigned char)value[i];
        if (character == 0 || character < 0x20 || character == 0x7f) {
            mp_raise_ValueError(MP_ERROR_TEXT("shot recipe text contains control bytes"));
        }
    }
    memcpy(destination, value, length);
    destination[length] = '\0';
    (void)field;
}

static uint32_t shot_uint32(mp_obj_t object, uint32_t minimum,
                            uint32_t maximum) {
    if (object == mp_const_true || object == mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("shot numeric fields must be integers"));
    }
    mp_int_t value = mp_obj_get_int(object);
    if (value < (mp_int_t)minimum || (uint64_t)value > maximum) {
        mp_raise_ValueError(MP_ERROR_TEXT("shot integer is out of range"));
    }
    return (uint32_t)value;
}

static float shot_real(mp_obj_t object) {
    if (object == mp_const_true || object == mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("shot numeric fields must be numbers"));
    }
    mp_float_t value = mp_obj_get_float(object);
    if (!isfinite((double)value)) {
        mp_raise_ValueError(MP_ERROR_TEXT("shot numeric field must be finite"));
    }
    return (float)value;
}

static float shot_optional_real(mp_obj_t object) {
    return object == mp_const_none ? 0.0f : shot_real(object);
}

static uint32_t submit_shot_request(coffee_shot_request_t *request) {
    uint32_t job_id = coffee_data_plane_shot_submit(request);
    if (job_id == 0) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("shot storage request was rejected"));
    }
    return job_id;
}

static void shot_recipe_fields(coffee_shot_recipe_input_t *recipe,
                               const mp_obj_t *args, size_t first,
                               bool has_target_temperature,
                               bool has_pump_strength,
                               size_t argument_count) {
    shot_copy_text(recipe->name, sizeof(recipe->name), args[first], "name");
    shot_copy_text(recipe->coffee_kind, sizeof(recipe->coffee_kind),
                   args[first + 1], "coffee_kind");
    shot_copy_text(recipe->coffee_beans, sizeof(recipe->coffee_beans),
                   args[first + 2], "coffee_beans");
    recipe->coffee_weight_g = shot_real(args[first + 3]);
    recipe->grind_number = (uint8_t)shot_uint32(args[first + 4], 1, 31);
    char grind_letter[2];
    shot_copy_text(grind_letter, sizeof(grind_letter), args[first + 5],
                   "grind_letter");
    if (grind_letter[1] != '\0' || grind_letter[0] < 'A' ||
        grind_letter[0] > 'I') {
        mp_raise_ValueError(MP_ERROR_TEXT("Sette grind letter must be A through I"));
    }
    recipe->grind_letter = grind_letter[0];
    recipe->target_time_s = shot_real(args[first + 6]);
    recipe->target_output_g = shot_real(args[first + 7]);
    recipe->target_temperature_c = has_target_temperature ?
        shot_optional_real(args[first + 8]) : 0.0f;
    recipe->pump_strength_percent = has_pump_strength ?
        (uint8_t)shot_uint32(args[first + 9], 0, 100) : 100U;
    recipe->preinfusion_enabled = 0;
    recipe->preinfusion_start_percent = 30U;
    recipe->preinfusion_target_pressure_mbar = 3000U;
    recipe->bloom_duration_s = 5.0f;
    recipe->pressurized_bloom_duration_s = 0.0f;
    if (argument_count > first + 10) {
        if (args[first + 10] != mp_const_true &&
            args[first + 10] != mp_const_false) {
            mp_raise_ValueError(MP_ERROR_TEXT(
                "preinfusion_enabled must be a boolean"));
        }
        recipe->preinfusion_enabled = args[first + 10] == mp_const_true;
    }
    if (argument_count > first + 11)
        recipe->preinfusion_start_percent =
            (uint8_t)shot_uint32(args[first + 11], 1, 100);
    if (argument_count > first + 12)
        recipe->preinfusion_target_pressure_mbar =
            (uint16_t)shot_uint32(args[first + 12], 100, 11000);
    if (argument_count > first + 13) {
        recipe->bloom_duration_s = shot_real(args[first + 13]);
        if (recipe->bloom_duration_s < 0.1f ||
            recipe->bloom_duration_s > 30.0f) {
            mp_raise_ValueError(MP_ERROR_TEXT(
                "bloom_duration_s must be at least 0.1 and at most 30"));
        }
    }
    if (argument_count > first + 14) {
        recipe->pressurized_bloom_duration_s = shot_real(args[first + 14]);
        if (recipe->pressurized_bloom_duration_s < 0.0f ||
            recipe->pressurized_bloom_duration_s > 30.0f) {
            mp_raise_ValueError(MP_ERROR_TEXT(
                "pressurized_bloom_duration_s must be from 0 to 30"));
        }
    }
}

static mp_obj_t coffee_uart_recipe_create(size_t n_args,
                                          const mp_obj_t *args) {
    if (n_args < 9 || n_args > 16) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "recipe_create expects recipe fields and up to five optional preinfusion fields"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECIPE_CREATE;
    shot_copy_text(request.recipe.id, sizeof(request.recipe.id), args[0], "id");
    shot_recipe_fields(&request.recipe, args, 1, n_args >= 10,
                       n_args >= 11, n_args);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recipe_create_obj,
    9, 16, coffee_uart_recipe_create);

static mp_obj_t coffee_uart_recipe_revise(size_t n_args,
                                          const mp_obj_t *args) {
    if (n_args < 10 || n_args > 17) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "recipe_revise expects recipe fields and up to five optional preinfusion fields"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECIPE_REVISE;
    shot_copy_text(request.recipe.id, sizeof(request.recipe.id), args[0], "id");
    request.recipe.expected_revision = shot_uint32(args[1], 1, UINT32_MAX);
    shot_recipe_fields(&request.recipe, args, 2, n_args >= 11,
                       n_args >= 12, n_args);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recipe_revise_obj,
    10, 17, coffee_uart_recipe_revise);

static mp_obj_t coffee_uart_recipe_profile_save(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    coffee_shot_recipe_input_t recipe = {};
    shot_copy_text(recipe.id, sizeof(recipe.id), args[0], "id");
    recipe.expected_revision = shot_uint32(args[1], 0, UINT32_MAX);
    shot_copy_text(recipe.name, sizeof(recipe.name), args[2], "name");
    recipe.coffee_weight_g = shot_optional_real(args[3]);
    recipe.target_output_g = shot_optional_real(args[4]);
    recipe.target_time_s = shot_optional_real(args[5]);
    recipe.target_temperature_c = shot_optional_real(args[6]);
    const uint32_t kind = shot_uint32(args[7], COFFEE_RECIPE_STAGES, COFFEE_RECIPE_DRAFT);
    mp_buffer_info_t program;
    mp_get_buffer_raise(args[8], &program, MP_BUFFER_READ);
    if (program.len != (kind == COFFEE_RECIPE_STAGES ? sizeof(coffee_profile_program_t) : 0))
        mp_raise_ValueError(MP_ERROR_TEXT("invalid recipe program length"));
    size_t length = 0;
    const char *text = mp_obj_str_get_data(args[9], &length);
    if (length == 0 || length > COFFEE_RECIPE_PROFILE_MAX_TEXT ||
        text[0] != '{' || text[length - 1] != '}')
        mp_raise_ValueError(MP_ERROR_TEXT("invalid recipe profile document"));
    // The queued request is copied by value. Its profile pointer owns this
    // allocation, so keep the profile first and the binding request off-stack.
    struct RecipeWrite {
        coffee_profile_write_t profile;
        coffee_shot_request_t request;
    };
    struct RecipeWrite *write = (struct RecipeWrite *)
        coffee_uart_binding_scratch_alloc(sizeof(*write) + length);
    memset(write, 0, sizeof(*write));
    coffee_profile_write_t *profile = &write->profile;
    profile->kind = kind;
    if (kind == COFFEE_RECIPE_STAGES) {
        memcpy(&profile->program, program.buf, program.len);
        if (!coffee_profile_program_valid(&profile->program)) {
            heap_caps_free(profile);
            mp_raise_ValueError(MP_ERROR_TEXT("invalid recipe stage program"));
        }
        const coffee_profile_stage_t *first = &profile->program.stages[0];
        if (first->pump == COFFEE_PROFILE_PUMP_DRIVE)
            recipe.pump_strength_percent = first->curve ?
                (uint8_t)first->start : (uint8_t)first->end;
    }
    profile->text_length = length;
    profile->text = (char *)(write + 1);
    memcpy((void *)profile->text, text, length);
    recipe.profile = profile;
    write->request.recipe = recipe;
    write->request.kind = recipe.expected_revision == 0 ?
        COFFEE_SHOT_REQUEST_RECIPE_CREATE : COFFEE_SHOT_REQUEST_RECIPE_REVISE;
    const uint32_t job_id = coffee_data_plane_shot_submit(&write->request);
    if (job_id == 0) {
        heap_caps_free(profile);
        mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("shot storage request was rejected"));
    }
    return mp_obj_new_int_from_uint(job_id);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recipe_profile_save_obj,
    10, 10, coffee_uart_recipe_profile_save);

static mp_obj_t coffee_uart_recipe_archive(size_t n_args,
                                           const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "recipe_archive expects id and expected revision"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECIPE_ARCHIVE;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.revision = shot_uint32(args[1], 1, UINT32_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recipe_archive_obj,
    2, 2, coffee_uart_recipe_archive);

static mp_obj_t coffee_uart_recipe_select(size_t n_args,
                                          const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT("recipe_select expects id and revision"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECIPE_SELECT;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.revision = shot_uint32(args[1], 1, UINT32_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recipe_select_obj,
    2, 2, coffee_uart_recipe_select);

static mp_obj_t coffee_uart_recipe_detail(size_t n_args,
                                          const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT("recipe_detail expects id and revision"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECIPE_DETAIL;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.revision = shot_uint32(args[1], 0, UINT32_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recipe_detail_obj,
    2, 2, coffee_uart_recipe_detail);

static mp_obj_t coffee_uart_recipe_page(size_t n_args,
                                        const mp_obj_t *args) {
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECIPE_PAGE;
    request.offset = shot_uint32(args[0], 0, 100000);
    request.limit = (uint16_t)shot_uint32(args[1], 1, COFFEE_RECIPE_PAGE_MAX);
    if (args[2] != mp_const_true && args[2] != mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("include_archived must be boolean"));
    }
    request.include_archived = args[2] == mp_const_true;
    if (n_args == 4 && args[3] != mp_const_true && args[3] != mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("include_drafts must be boolean"));
    }
    request.exclude_drafts = n_args < 4 || args[3] != mp_const_true;
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
