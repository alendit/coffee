// Reads that return a full recipe supply the joined recipe (r) and revision (rr).
// The caller chooses the revision in its JOIN or WHERE clause.
#define COFFEE_RECIPE_FIELDS \
    "r.id,rr.revision,rr.name,rr.coffee_kind,rr.coffee_beans," \
    "r.is_unspecified,r.archived,rr.coffee_weight_g,rr.grind_number," \
    "rr.grind_letter,rr.target_time_s,rr.target_output_g," \
    "rr.target_temperature_c,rr.pump_strength_percent," \
    "rr.preinfusion_enabled,rr.preinfusion_start_percent," \
    "rr.preinfusion_target_pressure_mbar,rr.bloom_duration_s," \
    "rr.profile_kind,rr.stage_count,rr.pressurized_bloom_duration_s"

void read_recipe(sqlite3_stmt *statement, int first, coffee_shot_recipe_t *recipe) {
    memset(recipe, 0, sizeof(*recipe));
    auto text = [statement, first](int offset) {
        const auto *value = sqlite3_column_text(statement, first + offset);
        return value ? reinterpret_cast<const char *>(value) : "";
    };
    auto integer = [statement, first](int offset) {
        return sqlite3_column_int(statement, first + offset);
    };
    auto number = [statement, first](int offset) {
        return static_cast<float>(sqlite3_column_double(statement, first + offset));
    };
    coffee_text_copy(recipe->id, sizeof(recipe->id), text(0));
    recipe->revision = static_cast<uint32_t>(sqlite3_column_int64(statement, first + 1));
    coffee_text_copy(recipe->name, sizeof(recipe->name), text(2));
    coffee_text_copy(recipe->coffee_kind, sizeof(recipe->coffee_kind), text(3));
    coffee_text_copy(recipe->coffee_beans, sizeof(recipe->coffee_beans), text(4));
    recipe->is_unspecified = integer(5);
    recipe->archived = integer(6);
    recipe->coffee_weight_g = number(7);
    recipe->grind_number = integer(8);
    recipe->grind_letter = text(9)[0];
    recipe->target_time_s = number(10);
    recipe->target_output_g = number(11);
    recipe->target_temperature_c = number(12);
    recipe->pump_strength_percent = integer(13);
    recipe->preinfusion_enabled = integer(14);
    recipe->preinfusion_start_percent = integer(15);
    recipe->preinfusion_target_pressure_mbar = integer(16);
    recipe->bloom_duration_s = number(17);
    recipe->profile_kind = integer(18);
    recipe->stage_count = integer(19);
    recipe->pressurized_bloom_duration_s = number(20);
}
