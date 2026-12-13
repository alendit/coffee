static mp_obj_t recipe_optional_text(const char *text) {
    return text[0] ? mp_obj_new_str(text, strlen(text)) : mp_const_none;
}

static mp_obj_t recipe_optional_quantity(float value) {
    return value > 0 ? mp_obj_new_float(value) : mp_const_none;
}

// Both the display and the recipe APIs receive detached native snapshots.
static mp_obj_t recipe_object(const coffee_shot_recipe_t *recipe) {
    const bool profiled = recipe->profile_kind != COFFEE_RECIPE_VICTORIA;
    mp_obj_t result = mp_obj_new_dict(profiled ? 21 : 19);
    dict_store(result, MP_QSTR_id, mp_obj_new_str(recipe->id, strlen(recipe->id)));
    dict_store(result, MP_QSTR_revision, mp_obj_new_int_from_uint(recipe->revision));
    dict_store(result, MP_QSTR_name, mp_obj_new_str(recipe->name, strlen(recipe->name)));
    dict_store(result, MP_QSTR_coffee_kind, recipe_optional_text(recipe->coffee_kind));
    dict_store(result, MP_QSTR_coffee_beans, recipe_optional_text(recipe->coffee_beans));
    dict_store(result, MP_QSTR_coffee_weight_g, recipe_optional_quantity(recipe->coffee_weight_g));
    dict_store(result, MP_QSTR_grind_number, recipe->grind_number ?
        mp_obj_new_int(recipe->grind_number) : mp_const_none);
    dict_store(result, MP_QSTR_grind_letter, recipe->grind_letter ?
        mp_obj_new_str(&recipe->grind_letter, 1) : mp_const_none);
    dict_store(result, MP_QSTR_target_time_s, recipe_optional_quantity(recipe->target_time_s));
    dict_store(result, MP_QSTR_target_output_g, recipe_optional_quantity(recipe->target_output_g));
    dict_store(result, MP_QSTR_target_temperature_c, recipe_optional_quantity(recipe->target_temperature_c));
    dict_store(result, MP_QSTR_pump_strength_percent, mp_obj_new_int(recipe->pump_strength_percent));
    dict_store(result, MP_QSTR_preinfusion_enabled, mp_obj_new_bool(recipe->preinfusion_enabled));
    dict_store(result, MP_QSTR_preinfusion_start_percent, mp_obj_new_int(recipe->preinfusion_start_percent));
    dict_store(result, MP_QSTR_preinfusion_target_pressure_mbar,
        mp_obj_new_int(recipe->preinfusion_target_pressure_mbar));
    dict_store(result, MP_QSTR_bloom_duration_s, mp_obj_new_float(recipe->bloom_duration_s));
    dict_store(result, MP_QSTR_pressurized_bloom_duration_s,
        mp_obj_new_float(recipe->pressurized_bloom_duration_s));
    dict_store(result, MP_QSTR_is_unspecified, mp_obj_new_bool(recipe->is_unspecified));
    dict_store(result, MP_QSTR_archived, mp_obj_new_bool(recipe->archived));
    if (profiled) {
        dict_store(result, MP_QSTR_profile_kind, recipe->profile_kind == COFFEE_RECIPE_STAGES ?
            MP_OBJ_NEW_QSTR(MP_QSTR_stages) : MP_OBJ_NEW_QSTR(MP_QSTR_draft));
        dict_store(result, MP_QSTR_stage_count, mp_obj_new_int(recipe->stage_count));
    }
    return result;
}

static mp_obj_t recipe_snapshot(bool live) {
    // The GC reclaims this per-call copy if building the dictionary raises.
    coffee_shot_recipe_t *recipe = m_new(coffee_shot_recipe_t, 1);
    bool available = live ? coffee_data_plane_live_recipe(recipe) :
                            coffee_data_plane_selected_recipe(recipe);
    mp_obj_t result = available ? recipe_object(recipe) : mp_const_none;
    m_del(coffee_shot_recipe_t, recipe, 1);
    if (!available && !live)
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("selected recipe snapshot is unavailable"));
    return result;
}

static mp_obj_t coffee_uart_recipe_selected(void) {
    return recipe_snapshot(false);
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_recipe_selected_obj,
                                 coffee_uart_recipe_selected);

static mp_obj_t coffee_uart_shot_live_recipe(void) {
    return recipe_snapshot(true);
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_shot_live_recipe_obj,
                                 coffee_uart_shot_live_recipe);
