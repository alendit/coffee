int mark_active_interrupted(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "UPDATE shots SET status=4,end_monotonic_us=NULL,"
        "quality_flags=quality_flags|64 WHERE status=1;"
        "UPDATE shots SET scale_tail_reason=7 WHERE scale_tail_reason=2",
        "mark prior active shots interrupted");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "recover shots");
    return commit_transaction(store);
}

void bind_recipe_fields(sqlite3_stmt *statement,
                        const coffee_shot_recipe_input_t *input,
                        int first_index) {
    bind_text(statement, first_index, input->name);
    bind_text(statement, first_index + 1, input->coffee_kind);
    bind_text(statement, first_index + 2, input->coffee_beans);
    sqlite3_bind_double(statement, first_index + 3, input->coffee_weight_g);
    sqlite3_bind_int(statement, first_index + 4, input->grind_number);
    char letter[2] = {input->grind_letter, '\0'};
    bind_text(statement, first_index + 5, letter);
    sqlite3_bind_double(statement, first_index + 6, input->target_time_s);
    sqlite3_bind_double(statement, first_index + 7, input->target_output_g);
    if (input->target_temperature_c > 0.0f)
        sqlite3_bind_double(statement, first_index + 8,
                            input->target_temperature_c);
    else
        sqlite3_bind_null(statement, first_index + 8);
    sqlite3_bind_int(statement, first_index + 9,
                      input->pump_strength_percent);
    sqlite3_bind_int(statement, first_index + 10,
                     input->preinfusion_enabled);
    sqlite3_bind_int(statement, first_index + 11,
                     input->preinfusion_start_percent);
    sqlite3_bind_int(statement, first_index + 12,
                     input->preinfusion_target_pressure_mbar);
    sqlite3_bind_double(statement, first_index + 13,
                        input->bloom_duration_s);
    sqlite3_bind_double(statement, first_index + 14,
                        input->pressurized_bloom_duration_s);
}

void read_recipe(sqlite3_stmt *statement, int first,
                 coffee_shot_recipe_t *recipe,
                 int temperature_column = -1,
                 int pump_strength_column = -1,
                 int preinfusion_enabled_column = -1,
                 int preinfusion_start_percent_column = -1,
                 int preinfusion_target_pressure_column = -1,
                 int bloom_duration_column = -1,
                 int profile_kind_column = -1,
                 int stage_count_column = -1,
                 int pressurized_bloom_duration_column = -1) {
    memset(recipe, 0, sizeof(*recipe));
    recipe->pump_strength_percent = 100U;
    recipe->preinfusion_start_percent = 30U;
    recipe->preinfusion_target_pressure_mbar = 3000U;
    recipe->bloom_duration_s = 5.0f;
    recipe->pressurized_bloom_duration_s = 0.0f;
    const unsigned char *text = nullptr;
#define COPY_COLUMN(member, index) \
    do { \
        text = sqlite3_column_text(statement, first + index); \
        if (text != nullptr) coffee_text_copy(recipe->member, sizeof(recipe->member), \
                                      reinterpret_cast<const char *>(text)); \
    } while (0)
    COPY_COLUMN(id, 0);
    recipe->revision = static_cast<uint32_t>(sqlite3_column_int64(statement, first + 1));
    COPY_COLUMN(name, 2);
    COPY_COLUMN(coffee_kind, 3);
    COPY_COLUMN(coffee_beans, 4);
    recipe->is_unspecified = static_cast<uint8_t>(sqlite3_column_int(statement, first + 5));
    recipe->archived = static_cast<uint8_t>(sqlite3_column_int(statement, first + 6));
    if (sqlite3_column_type(statement, first + 7) != SQLITE_NULL)
        recipe->coffee_weight_g = static_cast<float>(sqlite3_column_double(statement, first + 7));
    if (sqlite3_column_type(statement, first + 8) != SQLITE_NULL)
        recipe->grind_number = static_cast<uint8_t>(sqlite3_column_int(statement, first + 8));
    if (sqlite3_column_type(statement, first + 9) != SQLITE_NULL) {
        text = sqlite3_column_text(statement, first + 9);
        if (text != nullptr) recipe->grind_letter =
            reinterpret_cast<const char *>(text)[0];
    }
    if (sqlite3_column_type(statement, first + 10) != SQLITE_NULL)
        recipe->target_time_s = static_cast<float>(sqlite3_column_double(statement, first + 10));
    if (sqlite3_column_type(statement, first + 11) != SQLITE_NULL)
        recipe->target_output_g = static_cast<float>(sqlite3_column_double(statement, first + 11));
    if (temperature_column >= 0 &&
        sqlite3_column_type(statement, temperature_column) != SQLITE_NULL)
        recipe->target_temperature_c = static_cast<float>(
            sqlite3_column_double(statement, temperature_column));
    if (pump_strength_column >= 0 &&
        sqlite3_column_type(statement, pump_strength_column) != SQLITE_NULL)
        recipe->pump_strength_percent = static_cast<uint8_t>(
            sqlite3_column_int(statement, pump_strength_column));
    if (preinfusion_enabled_column >= 0)
        recipe->preinfusion_enabled = static_cast<uint8_t>(
            sqlite3_column_int(statement, preinfusion_enabled_column));
    if (preinfusion_start_percent_column >= 0)
        recipe->preinfusion_start_percent = static_cast<uint8_t>(
            sqlite3_column_int(statement, preinfusion_start_percent_column));
    if (preinfusion_target_pressure_column >= 0)
        recipe->preinfusion_target_pressure_mbar = static_cast<uint16_t>(
            sqlite3_column_int(statement, preinfusion_target_pressure_column));
    if (bloom_duration_column >= 0)
        recipe->bloom_duration_s = static_cast<float>(
            sqlite3_column_double(statement, bloom_duration_column));
    if (pressurized_bloom_duration_column >= 0)
        recipe->pressurized_bloom_duration_s = static_cast<float>(
            sqlite3_column_double(statement,
                pressurized_bloom_duration_column));
    if (profile_kind_column >= 0)
        recipe->profile_kind = sqlite3_column_int(statement, profile_kind_column);
    if (stage_count_column >= 0)
        recipe->stage_count = sqlite3_column_int(statement, stage_count_column);
#undef COPY_COLUMN
}

int read_shot_preinfusion(coffee_shot_store_t *store, const char *id,
                          coffee_shot_record_t *record) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT bloom_start_us,bloom_end_us,normal_brew_start_us,"
        "preinfusion_failure_reason,preinfusion_stop_request_failed "
        "FROM shots WHERE id=?", &statement, "read shot preinfusion");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        record->preinfusion.has_bloom_start_us =
            sqlite3_column_type(statement, 0) != SQLITE_NULL;
        if (record->preinfusion.has_bloom_start_us)
            record->preinfusion.bloom_start_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 0));
        record->preinfusion.has_bloom_end_us =
            sqlite3_column_type(statement, 1) != SQLITE_NULL;
        if (record->preinfusion.has_bloom_end_us)
            record->preinfusion.bloom_end_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 1));
        record->preinfusion.has_normal_brew_start_us =
            sqlite3_column_type(statement, 2) != SQLITE_NULL;
        if (record->preinfusion.has_normal_brew_start_us)
            record->preinfusion.normal_brew_start_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 2));
        record->preinfusion.failure_reason =
            static_cast<uint8_t>(sqlite3_column_int(statement, 3));
        record->preinfusion.stop_request_failed =
            static_cast<uint8_t>(sqlite3_column_int(statement, 4));
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_statement(store, statement, rc,
                            "read shot preinfusion");
}

int select_shot_row(coffee_shot_store_t *store, const char *sql,
                    const char *id, coffee_shot_record_t *record) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store, sql, &statement, "read shot");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        memset(record, 0, sizeof(*record));
        const unsigned char *value = sqlite3_column_text(statement, 0);
        coffee_text_copy(record->identity.id, sizeof(record->identity.id),
            value == nullptr ? id : reinterpret_cast<const char *>(value));
        coffee_text_copy(record->identity.recipe_id, sizeof(record->identity.recipe_id),
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 1)));
        record->identity.recipe_revision =
            static_cast<uint32_t>(sqlite3_column_int64(statement, 2));
        coffee_text_copy(record->identity.runtime_id,
            sizeof(record->identity.runtime_id),
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 3)));
        coffee_text_copy(record->identity.firmware_revision,
            sizeof(record->identity.firmware_revision),
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 4)));
        coffee_text_copy(record->identity.profile_revision,
            sizeof(record->identity.profile_revision),
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 5)));
        record->start_monotonic_us =
            static_cast<uint64_t>(sqlite3_column_int64(statement, 6));
        record->identity.start_monotonic_us = record->start_monotonic_us;
        record->has_start_utc = sqlite3_column_type(statement, 7) != SQLITE_NULL;
        if (record->has_start_utc) {
            record->start_utc_us = sqlite3_column_int64(statement, 7);
            record->identity.start_utc_us = record->start_utc_us;
        }
        record->has_end = sqlite3_column_type(statement, 8) != SQLITE_NULL;
        if (record->has_end)
            record->end_monotonic_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 8));
        record->status = static_cast<uint8_t>(sqlite3_column_int(statement, 9));
        record->quality_flags = static_cast<uint32_t>(sqlite3_column_int64(statement, 10));
        record->identity.metric_definition_revision =
            static_cast<uint32_t>(sqlite3_column_int64(statement, 11));
        memset(&record->recipe, 0, sizeof(record->recipe));
        coffee_text_copy(record->recipe.id, sizeof(record->recipe.id),
            record->identity.recipe_id);
        record->recipe.revision = record->identity.recipe_revision;
        const unsigned char *recipe_text = sqlite3_column_text(statement, 12);
        if (recipe_text != nullptr)
            coffee_text_copy(record->recipe.name, sizeof(record->recipe.name),
                reinterpret_cast<const char *>(recipe_text));
        recipe_text = sqlite3_column_text(statement, 13);
        if (recipe_text != nullptr)
            coffee_text_copy(record->recipe.coffee_kind,
                sizeof(record->recipe.coffee_kind), reinterpret_cast<const char *>(recipe_text));
        recipe_text = sqlite3_column_text(statement, 14);
        if (recipe_text != nullptr)
            coffee_text_copy(record->recipe.coffee_beans,
                sizeof(record->recipe.coffee_beans), reinterpret_cast<const char *>(recipe_text));
        record->recipe.is_unspecified = static_cast<uint8_t>(
            sqlite3_column_int(statement, 15));
        record->recipe.archived = static_cast<uint8_t>(
            sqlite3_column_int(statement, 16));
        if (sqlite3_column_type(statement, 17) != SQLITE_NULL)
            record->recipe.coffee_weight_g = static_cast<float>(
                sqlite3_column_double(statement, 17));
        if (sqlite3_column_type(statement, 18) != SQLITE_NULL)
            record->recipe.grind_number = static_cast<uint8_t>(
                sqlite3_column_int(statement, 18));
        if (sqlite3_column_type(statement, 19) != SQLITE_NULL) {
            recipe_text = sqlite3_column_text(statement, 19);
            if (recipe_text != nullptr)
                record->recipe.grind_letter =
                    reinterpret_cast<const char *>(recipe_text)[0];
        }
        if (sqlite3_column_type(statement, 20) != SQLITE_NULL)
            record->recipe.target_time_s = static_cast<float>(
                sqlite3_column_double(statement, 20));
        if (sqlite3_column_type(statement, 21) != SQLITE_NULL)
            record->recipe.target_output_g = static_cast<float>(
                sqlite3_column_double(statement, 21));
        if (sqlite3_column_type(statement, 22) != SQLITE_NULL)
            record->recipe.target_temperature_c = static_cast<float>(
                sqlite3_column_double(statement, 22));
        record->recipe.pump_strength_percent =
            static_cast<uint8_t>(sqlite3_column_int(statement, 23));
        record->recipe.preinfusion_enabled =
            static_cast<uint8_t>(sqlite3_column_int(statement, 24));
        record->recipe.preinfusion_start_percent =
            static_cast<uint8_t>(sqlite3_column_int(statement, 25));
        record->recipe.preinfusion_target_pressure_mbar =
            static_cast<uint16_t>(sqlite3_column_int(statement, 26));
        record->recipe.bloom_duration_s = static_cast<float>(
            sqlite3_column_double(statement, 27));
        record->recipe.pressurized_bloom_duration_s = static_cast<float>(
            sqlite3_column_double(statement, 43));
        record->scale_quality_flags = static_cast<uint32_t>(
            sqlite3_column_int64(statement, 28));
        record->has_scale_policy_revision =
            sqlite3_column_type(statement, 29) != SQLITE_NULL;
        if (record->has_scale_policy_revision)
            record->scale_policy_revision =
                static_cast<uint16_t>(sqlite3_column_int(statement, 29));
        record->has_scale_baseline =
            sqlite3_column_type(statement, 30) != SQLITE_NULL;
        if (record->has_scale_baseline)
            record->scale_baseline_weight_cg =
                sqlite3_column_int(statement, 30);
        if (sqlite3_column_type(statement, 31) != SQLITE_NULL)
            record->scale_baseline_start_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 31));
        if (sqlite3_column_type(statement, 32) != SQLITE_NULL)
            record->scale_baseline_end_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 32));
        record->has_cup_onset = sqlite3_column_type(statement, 33) != SQLITE_NULL;
        if (record->has_cup_onset)
            record->cup_onset_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 33));
        record->has_scale_tail_end =
            sqlite3_column_type(statement, 34) != SQLITE_NULL;
        if (record->has_scale_tail_end)
            record->scale_tail_end_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 34));
        record->has_last_weight_delta =
            sqlite3_column_type(statement, 35) != SQLITE_NULL;
        if (record->has_last_weight_delta)
            record->last_weight_delta_cg = sqlite3_column_int(statement, 35);
        record->has_final_yield =
            sqlite3_column_type(statement, 36) != SQLITE_NULL;
        if (record->has_final_yield)
            record->final_yield_cg = sqlite3_column_int(statement, 36);
        record->has_cup_duration =
            sqlite3_column_type(statement, 37) != SQLITE_NULL;
        if (record->has_cup_duration)
            record->cup_duration_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 37));
        record->has_scale_tail_reason =
            sqlite3_column_type(statement, 38) != SQLITE_NULL;
        if (record->has_scale_tail_reason)
            record->scale_tail_reason = static_cast<uint8_t>(
                sqlite3_column_int(statement, 38));
        record->identity.requested_monotonic_us =
            static_cast<uint64_t>(sqlite3_column_int64(statement, 39));
        record->identity.admission_monotonic_us =
            static_cast<uint64_t>(sqlite3_column_int64(statement, 40));
        record->recipe.profile_kind = sqlite3_column_int(statement, 41);
        record->recipe.stage_count = sqlite3_column_int(statement, 42);
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    rc = finish_statement(store, statement, rc, "read shot");
    if (rc != SQLITE_OK) return rc;
    return read_shot_preinfusion(store, id, record);
}

#define COFFEE_SHOT_SELECT_BASE \
    "SELECT s.id,s.recipe_id,s.recipe_revision,s.runtime_id,s.firmware_revision," \
    "s.profile_revision,s.start_monotonic_us,s.start_utc_us,s.end_monotonic_us," \
    "s.status,s.quality_flags,s.metric_definition_revision," \
    "rr.name,rr.coffee_kind,rr.coffee_beans," \
    "r.is_unspecified,r.archived,rr.coffee_weight_g,rr.grind_number," \
    "rr.grind_letter,rr.target_time_s,rr.target_output_g," \
    "rr.target_temperature_c,rr.pump_strength_percent," \
    "rr.preinfusion_enabled,rr.preinfusion_start_percent," \
    "rr.preinfusion_target_pressure_mbar,rr.bloom_duration_s," \
    "s.scale_quality_flags,s.scale_policy_revision,s.scale_baseline_weight_cg," \
    "s.scale_baseline_start_us,s.scale_baseline_end_us,s.cup_onset_us," \
    "s.scale_tail_end_us,s.last_weight_delta_cg,s.final_yield_cg,s.cup_duration_us," \
    "s.scale_tail_reason,s.requested_monotonic_us,s.admission_monotonic_us," \
    "rr.profile_kind,rr.stage_count,rr.pressurized_bloom_duration_s " \
    "FROM shots s JOIN recipes r ON r.id=s.recipe_id " \
    "JOIN recipe_revisions rr ON rr.recipe_id=s.recipe_id AND rr.revision=s.recipe_revision "

const char kShotSelect[] =
    COFFEE_SHOT_SELECT_BASE "WHERE s.id=?";
const char kShotPageSelect[] =
    COFFEE_SHOT_SELECT_BASE "ORDER BY s.rowid DESC LIMIT ? OFFSET ?";

#define COFFEE_SHOT_STATISTICS_SELECT_BASE \
    "SELECT s.id,s.start_utc_us,s.recipe_id,s.recipe_revision,rr.name," \
    "rr.coffee_weight_g,s.final_yield_cg " \
    "FROM shots s JOIN recipe_revisions rr " \
    "ON rr.recipe_id=s.recipe_id AND rr.revision=s.recipe_revision " \
    "WHERE s.start_utc_us>=? AND s.start_utc_us<? AND s.status IN (?,?) " \
    "AND s.end_monotonic_us IS NOT NULL AND s.rowid<=? "

const char kShotStatisticsFirstPageSelect[] =
    COFFEE_SHOT_STATISTICS_SELECT_BASE \
    "ORDER BY s.start_utc_us DESC,s.id DESC LIMIT ?";
const char kShotStatisticsSameTimePageSelect[] =
    COFFEE_SHOT_STATISTICS_SELECT_BASE \
    "AND s.start_utc_us=? AND s.id<? " \
    "ORDER BY s.start_utc_us DESC,s.id DESC LIMIT ?";

#undef COFFEE_SHOT_STATISTICS_SELECT_BASE

#undef COFFEE_SHOT_SELECT_BASE

int update_durable_pressure_event_sequence(coffee_shot_store_t *store,
                                           const coffee_shot_event_t *event,
                                           bool contiguous) {
    sqlite3_stmt *statement = s_admission_state->durable_pressure_sequence_update;
    int rc = reset_cached_statement(store, statement, "reset durable pressure shot sequence");
    if (rc != SQLITE_OK) return rc;
    sqlite3_bind_int64(statement, 1,
        static_cast<sqlite3_int64>(event->sequence));
    sqlite3_bind_int(statement, 2, contiguous ? 1 : 0);
    bind_text(statement, 3, event->start.id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) {
        if (sqlite3_changes(db(store)) != 1) rc = SQLITE_NOTFOUND;
        else rc = SQLITE_OK;
    }
    return finish_cached_statement(store, statement, rc,
                            "update durable pressure shot sequence");
}

int read_shot_sequence(coffee_shot_store_t *store, const char *id,
                       int64_t *last_sequence, uint8_t *status,
                       bool *contiguous, bool *has_end,
                       uint64_t *start_us, uint64_t *end_us,
                       uint8_t *tail_reason, uint64_t *tail_end_us) {
    sqlite3_stmt *statement = s_admission_state->durable_sequence;
    int rc = reset_cached_statement(store, statement, "reset durable shot sequence lookup");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        *last_sequence = sqlite3_column_int64(statement, 0);
        *status = static_cast<uint8_t>(sqlite3_column_int(statement, 1));
        *contiguous = sqlite3_column_int(statement, 2) != 0;
        if (start_us != nullptr)
            *start_us = static_cast<uint64_t>(sqlite3_column_int64(statement, 3));
        *has_end = sqlite3_column_type(statement, 4) != SQLITE_NULL;
        if (*has_end && end_us != nullptr)
            *end_us = static_cast<uint64_t>(sqlite3_column_int64(statement, 4));
        if (tail_reason != nullptr)
            *tail_reason = sqlite3_column_type(statement, 5) == SQLITE_NULL ? 0 :
                static_cast<uint8_t>(sqlite3_column_int(statement, 5));
        if (tail_end_us != nullptr && sqlite3_column_type(statement, 6) != SQLITE_NULL)
            *tail_end_us = static_cast<uint64_t>(sqlite3_column_int64(statement, 6));
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_cached_statement(store, statement, rc, "read shot sequence");
}
