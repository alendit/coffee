void bind_recipe_fields(const Statement &statement,
                        const coffee_shot_recipe_input_t *input,
                        int first_index) {
    bind_text(statement, first_index, input->name);
    bind_text(statement, first_index + 1, input->coffee_kind);
    bind_text(statement, first_index + 2, input->coffee_beans);
    statement.bind_double(first_index + 3, input->coffee_weight_g);
    statement.bind_int(first_index + 4, input->grind_number);
    char letter[2] = {input->grind_letter, '\0'};
    bind_text(statement, first_index + 5, letter);
    statement.bind_double(first_index + 6, input->target_time_s);
    statement.bind_double(first_index + 7, input->target_output_g);
    if (input->target_temperature_c > 0.0f)
        statement.bind_double(first_index + 8,
                            input->target_temperature_c);
    else
        statement.bind_null(first_index + 8);
    statement.bind_int(first_index + 9,
                      input->pump_strength_percent);
    statement.bind_int(first_index + 10,
                     input->preinfusion_enabled);
    statement.bind_int(first_index + 11,
                     input->preinfusion_start_percent);
    statement.bind_int(first_index + 12,
                     input->preinfusion_target_pressure_mbar);
    statement.bind_double(first_index + 13,
                        input->bloom_duration_s);
    statement.bind_double(first_index + 14,
                        input->pressurized_bloom_duration_s);
}

int read_shot_preinfusion(coffee_shot_store_t *store, const char *id,
                          coffee_shot_record_t *record) {
    Statement statement;
    int rc = prepare(store,
        "SELECT bloom_start_us,bloom_end_us,normal_brew_start_us,"
        "preinfusion_failure_reason,preinfusion_stop_request_failed,stop_reason "
        "FROM shots WHERE id=?", &statement, "read shot preinfusion");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = statement.step();
    if (rc == SQLITE_ROW) {
        record->preinfusion.has_bloom_start_us =
            statement.column_type(0) != SQLITE_NULL;
        if (record->preinfusion.has_bloom_start_us)
            record->preinfusion.bloom_start_us =
                static_cast<uint64_t>(statement.column_int64(0));
        record->preinfusion.has_bloom_end_us =
            statement.column_type(1) != SQLITE_NULL;
        if (record->preinfusion.has_bloom_end_us)
            record->preinfusion.bloom_end_us =
                static_cast<uint64_t>(statement.column_int64(1));
        record->preinfusion.has_normal_brew_start_us =
            statement.column_type(2) != SQLITE_NULL;
        if (record->preinfusion.has_normal_brew_start_us)
            record->preinfusion.normal_brew_start_us =
                static_cast<uint64_t>(statement.column_int64(2));
        record->preinfusion.failure_reason =
            static_cast<uint8_t>(statement.column_int(3));
        record->preinfusion.stop_request_failed =
            static_cast<uint8_t>(statement.column_int(4));
        if (statement.column_type(5) != SQLITE_NULL)
            coffee_text_copy(record->stop_reason, sizeof(record->stop_reason),
                reinterpret_cast<const char *>(statement.column_text(5)));
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_statement(store, statement, rc,
                            "read shot preinfusion");
}

int select_shot_row(coffee_shot_store_t *store, const char *sql,
                    const char *id, coffee_shot_record_t *record) {
    Statement statement;
    int rc = prepare(store, sql, &statement, "read shot");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = statement.step();
    if (rc == SQLITE_ROW) {
        memset(record, 0, sizeof(*record));
        const unsigned char *value = statement.column_text(0);
        coffee_text_copy(record->identity.id, sizeof(record->identity.id),
            value == nullptr ? id : reinterpret_cast<const char *>(value));
        coffee_text_copy(record->identity.runtime_id,
            sizeof(record->identity.runtime_id),
            reinterpret_cast<const char *>(statement.column_text(1)));
        coffee_text_copy(record->identity.firmware_revision,
            sizeof(record->identity.firmware_revision),
            reinterpret_cast<const char *>(statement.column_text(2)));
        coffee_text_copy(record->identity.profile_revision,
            sizeof(record->identity.profile_revision),
            reinterpret_cast<const char *>(statement.column_text(3)));
        record->start_monotonic_us =
            static_cast<uint64_t>(statement.column_int64(4));
        record->identity.start_monotonic_us = record->start_monotonic_us;
        record->has_start_utc = statement.column_type(5) != SQLITE_NULL;
        if (record->has_start_utc) {
            record->start_utc_us = statement.column_int64(5);
            record->identity.start_utc_us = record->start_utc_us;
        }
        record->has_end = statement.column_type(6) != SQLITE_NULL;
        if (record->has_end)
            record->end_monotonic_us =
                static_cast<uint64_t>(statement.column_int64(6));
        record->status = static_cast<uint8_t>(statement.column_int(7));
        record->quality_flags = static_cast<uint32_t>(statement.column_int64(8));
        record->identity.metric_definition_revision =
            static_cast<uint32_t>(statement.column_int64(9));
        record->scale_quality_flags = static_cast<uint32_t>(
            statement.column_int64(10));
        record->has_scale_policy_revision =
            statement.column_type(11) != SQLITE_NULL;
        if (record->has_scale_policy_revision)
            record->scale_policy_revision =
                static_cast<uint16_t>(statement.column_int(11));
        record->has_scale_baseline =
            statement.column_type(12) != SQLITE_NULL;
        if (record->has_scale_baseline)
            record->scale_baseline_weight_cg =
                statement.column_int(12);
        if (statement.column_type(13) != SQLITE_NULL)
            record->scale_baseline_start_us =
                static_cast<uint64_t>(statement.column_int64(13));
        if (statement.column_type(14) != SQLITE_NULL)
            record->scale_baseline_end_us =
                static_cast<uint64_t>(statement.column_int64(14));
        record->has_cup_onset = statement.column_type(15) != SQLITE_NULL;
        if (record->has_cup_onset)
            record->cup_onset_us =
                static_cast<uint64_t>(statement.column_int64(15));
        record->has_scale_tail_end =
            statement.column_type(16) != SQLITE_NULL;
        if (record->has_scale_tail_end)
            record->scale_tail_end_us =
                static_cast<uint64_t>(statement.column_int64(16));
        record->has_last_weight_delta =
            statement.column_type(17) != SQLITE_NULL;
        if (record->has_last_weight_delta)
            record->last_weight_delta_cg = statement.column_int(17);
        record->has_final_yield =
            statement.column_type(18) != SQLITE_NULL;
        if (record->has_final_yield)
            record->final_yield_cg = statement.column_int(18);
        record->has_cup_duration =
            statement.column_type(19) != SQLITE_NULL;
        if (record->has_cup_duration)
            record->cup_duration_us =
                static_cast<uint64_t>(statement.column_int64(19));
        record->has_scale_tail_reason =
            statement.column_type(20) != SQLITE_NULL;
        if (record->has_scale_tail_reason)
            record->scale_tail_reason = static_cast<uint8_t>(
                statement.column_int(20));
        record->identity.requested_monotonic_us =
            static_cast<uint64_t>(statement.column_int64(21));
        record->identity.admission_monotonic_us =
            static_cast<uint64_t>(statement.column_int64(22));
        read_recipe(statement, 23, &record->recipe);
        coffee_text_copy(record->identity.recipe_id, sizeof(record->identity.recipe_id),
                         record->recipe.id);
        record->identity.recipe_revision = record->recipe.revision;
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    rc = finish_statement(store, statement, rc, "read shot");
    if (rc != SQLITE_OK) return rc;
    return read_shot_preinfusion(store, id, record);
}

#define COFFEE_SHOT_RECIPE_JOIN \
    " FROM shots s JOIN recipes r ON r.id=s.recipe_id " \
    "JOIN recipe_revisions rr ON rr.recipe_id=s.recipe_id AND rr.revision=s.recipe_revision "

const char kShotSelect[] =
    "SELECT s.id,s.runtime_id,s.firmware_revision,s.profile_revision,"
    "s.start_monotonic_us,s.start_utc_us,s.end_monotonic_us,"
    "s.status,s.quality_flags,s.metric_definition_revision,"
    "s.scale_quality_flags,s.scale_policy_revision,s.scale_baseline_weight_cg,"
    "s.scale_baseline_start_us,s.scale_baseline_end_us,s.cup_onset_us,"
    "s.scale_tail_end_us,s.last_weight_delta_cg,s.final_yield_cg,s.cup_duration_us,"
    "s.scale_tail_reason,s.requested_monotonic_us,s.admission_monotonic_us,"
    COFFEE_RECIPE_FIELDS COFFEE_SHOT_RECIPE_JOIN "WHERE s.id=?";

const char kShotPageSelect[] =
    "SELECT s.id" COFFEE_SHOT_RECIPE_JOIN "ORDER BY s.rowid DESC LIMIT ? OFFSET ?";

#undef COFFEE_SHOT_RECIPE_JOIN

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
