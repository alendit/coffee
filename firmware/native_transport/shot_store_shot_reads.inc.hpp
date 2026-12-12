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

int read_shot_preinfusion(coffee_shot_store_t *store, const char *id,
                          coffee_shot_record_t *record) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT bloom_start_us,bloom_end_us,normal_brew_start_us,"
        "preinfusion_failure_reason,preinfusion_stop_request_failed,stop_reason "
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
        if (sqlite3_column_type(statement, 5) != SQLITE_NULL)
            coffee_text_copy(record->stop_reason, sizeof(record->stop_reason),
                reinterpret_cast<const char *>(sqlite3_column_text(statement, 5)));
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
        coffee_text_copy(record->identity.runtime_id,
            sizeof(record->identity.runtime_id),
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 1)));
        coffee_text_copy(record->identity.firmware_revision,
            sizeof(record->identity.firmware_revision),
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 2)));
        coffee_text_copy(record->identity.profile_revision,
            sizeof(record->identity.profile_revision),
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 3)));
        record->start_monotonic_us =
            static_cast<uint64_t>(sqlite3_column_int64(statement, 4));
        record->identity.start_monotonic_us = record->start_monotonic_us;
        record->has_start_utc = sqlite3_column_type(statement, 5) != SQLITE_NULL;
        if (record->has_start_utc) {
            record->start_utc_us = sqlite3_column_int64(statement, 5);
            record->identity.start_utc_us = record->start_utc_us;
        }
        record->has_end = sqlite3_column_type(statement, 6) != SQLITE_NULL;
        if (record->has_end)
            record->end_monotonic_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 6));
        record->status = static_cast<uint8_t>(sqlite3_column_int(statement, 7));
        record->quality_flags = static_cast<uint32_t>(sqlite3_column_int64(statement, 8));
        record->identity.metric_definition_revision =
            static_cast<uint32_t>(sqlite3_column_int64(statement, 9));
        record->scale_quality_flags = static_cast<uint32_t>(
            sqlite3_column_int64(statement, 10));
        record->has_scale_policy_revision =
            sqlite3_column_type(statement, 11) != SQLITE_NULL;
        if (record->has_scale_policy_revision)
            record->scale_policy_revision =
                static_cast<uint16_t>(sqlite3_column_int(statement, 11));
        record->has_scale_baseline =
            sqlite3_column_type(statement, 12) != SQLITE_NULL;
        if (record->has_scale_baseline)
            record->scale_baseline_weight_cg =
                sqlite3_column_int(statement, 12);
        if (sqlite3_column_type(statement, 13) != SQLITE_NULL)
            record->scale_baseline_start_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 13));
        if (sqlite3_column_type(statement, 14) != SQLITE_NULL)
            record->scale_baseline_end_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 14));
        record->has_cup_onset = sqlite3_column_type(statement, 15) != SQLITE_NULL;
        if (record->has_cup_onset)
            record->cup_onset_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 15));
        record->has_scale_tail_end =
            sqlite3_column_type(statement, 16) != SQLITE_NULL;
        if (record->has_scale_tail_end)
            record->scale_tail_end_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 16));
        record->has_last_weight_delta =
            sqlite3_column_type(statement, 17) != SQLITE_NULL;
        if (record->has_last_weight_delta)
            record->last_weight_delta_cg = sqlite3_column_int(statement, 17);
        record->has_final_yield =
            sqlite3_column_type(statement, 18) != SQLITE_NULL;
        if (record->has_final_yield)
            record->final_yield_cg = sqlite3_column_int(statement, 18);
        record->has_cup_duration =
            sqlite3_column_type(statement, 19) != SQLITE_NULL;
        if (record->has_cup_duration)
            record->cup_duration_us =
                static_cast<uint64_t>(sqlite3_column_int64(statement, 19));
        record->has_scale_tail_reason =
            sqlite3_column_type(statement, 20) != SQLITE_NULL;
        if (record->has_scale_tail_reason)
            record->scale_tail_reason = static_cast<uint8_t>(
                sqlite3_column_int(statement, 20));
        record->identity.requested_monotonic_us =
            static_cast<uint64_t>(sqlite3_column_int64(statement, 21));
        record->identity.admission_monotonic_us =
            static_cast<uint64_t>(sqlite3_column_int64(statement, 22));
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
