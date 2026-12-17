extern "C" int coffee_shot_store_shot_page(
    coffee_shot_store_t *store, uint32_t offset, uint16_t limit,
    coffee_shot_page_t *page) {
    if (store == nullptr || !store->ready || page == nullptr ||
        validate_page(offset, limit, COFFEE_SHOT_PAGE_MAX) != SQLITE_OK)
        return SQLITE_RANGE;
    memset(page, 0, sizeof(*page));
    char ids[COFFEE_SHOT_PAGE_MAX][COFFEE_SHOT_ID_BYTES] = {};
    Statement statement;
    int rc = prepare(store, "SELECT count(*) FROM shots", &statement, "count shot page");
    if (rc != SQLITE_OK) return rc;
    rc = statement.step();
    if (rc == SQLITE_ROW) page->total_count = static_cast<uint32_t>(statement.column_int64(0));
    rc = finish_statement(store, statement, rc == SQLITE_ROW ? SQLITE_OK : rc, "count shot page");
    if (rc != SQLITE_OK) return rc;
    rc = prepare(store, kShotPageSelect, &statement, "prepare shot page");
    if (rc != SQLITE_OK) return rc;
    statement.bind_int(1, limit + 1);
    statement.bind_int64(2, offset);
    while ((rc = statement.step()) == SQLITE_ROW) {
        if (page->count == limit) {
            page->eof = 0;
            break;
        }
        const unsigned char *id = statement.column_text(0);
        if (id == nullptr) {
            rc = SQLITE_CORRUPT;
            break;
        }
        coffee_text_copy(ids[page->count], sizeof(ids[page->count]),
            reinterpret_cast<const char *>(id));
        ++page->count;
    }
    if (rc == SQLITE_DONE) page->eof = 1;
    else if (rc != SQLITE_ROW && rc != SQLITE_CORRUPT) {
        rc = finish_statement(store, statement, rc, "read shot page");
        return rc;
    }
    rc = finish_statement(store, statement, rc == SQLITE_CORRUPT ? rc : SQLITE_OK,
                          "read shot page");
    if (rc != SQLITE_OK) return rc;
    page->next_offset = offset + page->count;
    for (uint16_t i = 0; i < page->count; ++i) {
        rc = select_shot_row(store, kShotSelect, ids[i], &page->shots[i]);
        if (rc != SQLITE_OK) return rc;
    }
    return SQLITE_OK;
}

static int read_shot_statistics_page_rows(
    coffee_shot_store_t *store, const char *sql,
    int64_t from_utc_us, int64_t range_end_utc_us, int64_t snapshot_rowid,
    bool same_time, int64_t cursor_start_utc_us, const char *cursor_id,
    uint16_t max_to_copy, coffee_shot_statistics_page_t *page) {
    Statement statement;
    int rc = prepare(store, sql, &statement,
                 "prepare shot statistics page");
    if (rc != SQLITE_OK) return rc;
    int bind_index = 1;
    statement.bind_int64(bind_index++, from_utc_us);
    statement.bind_int64(bind_index++, range_end_utc_us);
    statement.bind_int(bind_index++, COFFEE_SHOT_COMPLETE);
    // Recording quality can be incomplete even when the machine finished the shot.
    statement.bind_int(bind_index++, COFFEE_SHOT_INCOMPLETE);
    statement.bind_int64(bind_index++, snapshot_rowid);
    if (same_time) {
        statement.bind_int64(bind_index++, cursor_start_utc_us);
        bind_text(statement, bind_index++, cursor_id);
    }
    statement.bind_int(bind_index, max_to_copy + 1);

    uint16_t copied = 0;
    while ((rc = statement.step()) == SQLITE_ROW) {
        if (copied == max_to_copy) {
            page->has_more = 1;
            break;
        }
        coffee_shot_statistics_record_t &shot =
            page->shots[page->count];
        const unsigned char *id = statement.column_text(0);
        const unsigned char *recipe_id = statement.column_text(2);
        const unsigned char *recipe_name = statement.column_text(4);
        if (id == nullptr || recipe_id == nullptr || recipe_name == nullptr) {
            rc = SQLITE_CORRUPT;
            break;
        }
        coffee_text_copy(shot.id, sizeof(shot.id),
            reinterpret_cast<const char *>(id));
        shot.start_utc_us = statement.column_int64(1);
        coffee_text_copy(shot.recipe_id, sizeof(shot.recipe_id),
            reinterpret_cast<const char *>(recipe_id));
        shot.recipe_revision = static_cast<uint32_t>(
            statement.column_int64(3));
        coffee_text_copy(shot.recipe_name, sizeof(shot.recipe_name),
            reinterpret_cast<const char *>(recipe_name));
        if (statement.column_type(5) != SQLITE_NULL) {
            const double dry_dose_g = statement.column_double(5);
            if (isfinite(dry_dose_g) && dry_dose_g > 0.0) {
                shot.has_dry_dose = 1;
                shot.dry_dose_g = static_cast<float>(dry_dose_g);
            }
        }
        shot.has_final_yield =
            statement.column_type(6) != SQLITE_NULL;
        if (shot.has_final_yield)
            shot.final_yield_cg = statement.column_int(6);
        ++page->count;
        ++copied;
    }
    if (rc != SQLITE_DONE && rc != SQLITE_ROW && rc != SQLITE_CORRUPT) {
        return finish_statement(store, statement, rc,
                                "read shot statistics page");
    }
    rc = finish_statement(store, statement,
        rc == SQLITE_CORRUPT ? rc : SQLITE_OK,
        "read shot statistics page");
    return rc;
}

extern "C" int coffee_shot_store_shot_statistics_page(
    coffee_shot_store_t *store, int64_t from_utc_us, int64_t to_utc_us,
    bool has_snapshot, int64_t snapshot_rowid, bool has_cursor,
    int64_t cursor_start_utc_us, const char *cursor_id, uint16_t limit,
    coffee_shot_statistics_page_t *page) {
    if (store == nullptr || !store->ready || page == nullptr ||
        from_utc_us < 0 || to_utc_us <= from_utc_us || snapshot_rowid < 0 ||
        (!has_snapshot && snapshot_rowid != 0) ||
        (has_cursor && (!has_snapshot || cursor_start_utc_us < from_utc_us ||
            cursor_start_utc_us >= to_utc_us || !valid_entity_id(cursor_id))) ||
        (!has_cursor && cursor_id != nullptr && cursor_id[0] != '\0') ||
        validate_page(0, limit, COFFEE_SHOT_STATISTICS_PAGE_MAX) != SQLITE_OK)
        return SQLITE_RANGE;
    memset(page, 0, sizeof(*page));

    Statement statement;
    int rc = SQLITE_OK;
    if (!has_snapshot) {
        rc = prepare(store, "SELECT COALESCE(MAX(rowid),0) FROM shots",
                     &statement, "snapshot shot statistics page");
        if (rc != SQLITE_OK) return rc;
        rc = statement.step();
        if (rc == SQLITE_ROW) {
            page->snapshot_rowid = statement.column_int64(0);
            rc = SQLITE_OK;
        }
        rc = finish_statement(store, statement, rc,
                              "snapshot shot statistics page");
        if (rc != SQLITE_OK) return rc;
    } else {
        page->snapshot_rowid = snapshot_rowid;
    }

    if (!has_cursor) {
        return read_shot_statistics_page_rows(store,
            kShotStatisticsFirstPageSelect, from_utc_us, to_utc_us,
            page->snapshot_rowid, false, 0, nullptr, limit, page);
    }

    rc = read_shot_statistics_page_rows(store,
        kShotStatisticsSameTimePageSelect, from_utc_us, to_utc_us,
        page->snapshot_rowid, true, cursor_start_utc_us, cursor_id,
        limit, page);
    if (rc != SQLITE_OK || page->has_more) return rc;

    const uint16_t remaining = limit - page->count;
    // With a full equal-time slice, probe only one older row to decide EOF.
    return read_shot_statistics_page_rows(store,
        kShotStatisticsFirstPageSelect, from_utc_us, cursor_start_utc_us,
        page->snapshot_rowid, false, 0, nullptr, remaining, page);
}

extern "C" int coffee_shot_store_review(coffee_shot_store_t *store, const char *id,
                                        const coffee_shot_review_t *edit,
                                        coffee_shot_review_t *result) {
    if (!store || !store->ready || !valid_entity_id(id) || !result) return SQLITE_MISUSE;
    if (edit) {
        if (edit->revision >= INT32_MAX ||
            strnlen(edit->notes, sizeof(edit->notes)) == sizeof(edit->notes) ||
            strnlen(edit->modifier, sizeof(edit->modifier)) == sizeof(edit->modifier)) return SQLITE_RANGE;
        for (int score : edit->scores)
            if (score < -1 || score > 10) return SQLITE_RANGE;
    }
    Statement stmt;
    int rc = prepare(store,
        "SELECT r.revision,r.overall,r.sweetness,r.smoothness,r.acidity,r.notes,r.modifier "
        "FROM shots s LEFT JOIN shot_reviews r ON r.shot_id=s.id WHERE s.id=?",
        &stmt, "read shot review");
    if (rc != SQLITE_OK) return rc;
    bind_text(stmt, 1, id);
    rc = stmt.step();
    if (rc == SQLITE_ROW) {
        result->revision = stmt.column_int(0);
        for (int i = 0; i < 4; ++i)
            result->scores[i] = result->revision ? stmt.column_int(i + 1) : -1;
        const char *notes = reinterpret_cast<const char *>(stmt.column_text(5));
        const size_t bytes = stmt.column_bytes(5);
        const char *modifier = reinterpret_cast<const char *>(stmt.column_text(6));
        const size_t modifier_bytes = stmt.column_bytes(6);
        if (bytes >= sizeof(result->notes) || (result->revision && !notes) ||
            modifier_bytes >= sizeof(result->modifier)) rc = SQLITE_CORRUPT;
        else {
            if (bytes) memcpy(result->notes, notes, bytes);
            result->notes[bytes] = '\0';
            if (modifier_bytes) memcpy(result->modifier, modifier, modifier_bytes);
            result->modifier[modifier_bytes] = '\0';
            result->preserve_modifier = false;
            rc = SQLITE_OK;
        }
    } else if (rc == SQLITE_DONE) rc = SQLITE_NOTFOUND;
    rc = finish_statement(store, stmt, rc, "read shot review");
    if (rc == SQLITE_NOTFOUND) copy_error(store, "shot does not exist");
    if (rc != SQLITE_OK || !edit) return rc;
    if (result->revision != edit->revision) {
        copy_error(store, "shot review has changed");
        return SQLITE_CONSTRAINT;
    }
    rc = prepare(store,
        "INSERT INTO shot_reviews(shot_id,revision,overall,sweetness,smoothness,acidity,notes,modifier) "
        "VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(shot_id) DO UPDATE SET revision=excluded.revision,"
        "overall=excluded.overall,sweetness=excluded.sweetness,smoothness=excluded.smoothness,"
        "acidity=excluded.acidity,notes=excluded.notes,modifier=excluded.modifier "
        "WHERE shot_reviews.revision=excluded.revision-1",
        &stmt, "save shot review");
    if (rc != SQLITE_OK) return rc;
    bind_text(stmt, 1, id);
    stmt.bind_int(2, edit->revision + 1);
    for (int i = 0; i < 4; ++i) stmt.bind_int(i + 3, edit->scores[i]);
    bind_text(stmt, 7, edit->notes);
    if (!edit->preserve_modifier) memcpy(result->modifier, edit->modifier, sizeof(result->modifier));
    if (result->modifier[0]) bind_text(stmt, 8, result->modifier);
    else stmt.bind_null(8);
    rc = stmt.step();
    rc = finish_statement(store, stmt, rc == SQLITE_DONE ? SQLITE_OK : rc, "save shot review");
    if (rc != SQLITE_OK) return rc;
    if (!coffee_db_changes(storage_task_id(), store)) {
        copy_error(store, "shot review has changed");
        return SQLITE_CONSTRAINT;
    }
    memcpy(result->scores, edit->scores, sizeof(result->scores));
    memcpy(result->notes, edit->notes, sizeof(result->notes));
    ++result->revision;
    return SQLITE_OK;
}

extern "C" int coffee_shot_store_shot_detail(
    coffee_shot_store_t *store, const char *id,
    coffee_shot_record_t *record) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        record == nullptr) return SQLITE_MISUSE;
    int rc = select_shot_row(store, kShotSelect, id, record);
    if (rc == SQLITE_NOTFOUND) copy_error(store, "shot does not exist");
    if (rc != SQLITE_OK || record->recipe.profile_kind != COFFEE_RECIPE_STAGES) return rc;
    Statement statement;
    rc = prepare(store, "SELECT stage_trace FROM shots WHERE id=?",
                 &statement, "read shot stage trace");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = statement.step();
    if (rc == SQLITE_ROW) {
        const size_t bytes = statement.column_bytes(0);
        if (bytes > sizeof(record->profile_trace) ||
            bytes % sizeof(record->profile_trace[0]) != 0) rc = SQLITE_CORRUPT;
        else {
            if (bytes) memcpy(record->profile_trace, statement.column_blob(0), bytes);
            record->profile_trace_count = bytes / sizeof(record->profile_trace[0]);
            rc = SQLITE_OK;
        }
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_statement(store, statement, rc, "read shot stage trace");
}

static __attribute__((noinline)) int shot_sample_page_owner(
    coffee_shot_store_t *store, const char *id, uint32_t offset, uint16_t limit) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        validate_page(offset, limit,
            COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX) != SQLITE_OK) return SQLITE_RANGE;
    Statement statement;
    int rc = prepare(store, "SELECT 1 FROM shots WHERE id=?",
                     &statement, "check shot sample owner");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = statement.step();
    if (rc == SQLITE_ROW) rc = SQLITE_OK;
    else if (rc == SQLITE_DONE) rc = SQLITE_NOTFOUND;
    rc = finish_statement(store, statement, rc, "check shot sample owner");
    if (rc == SQLITE_NOTFOUND) copy_error(store, "shot does not exist");
    return rc;
}

extern "C" int coffee_shot_store_sample_page(
    coffee_shot_store_t *store, const char *id, uint32_t offset,
    uint16_t limit, coffee_shot_sample_page_t *page) {
    if (page == nullptr) return SQLITE_RANGE;
    int rc = shot_sample_page_owner(store, id, offset, limit);
    if (rc != SQLITE_OK) return rc;
    memset(page, 0, sizeof(*page));
    Statement statement;
    rc = prepare(store,
        "SELECT sample_index,cycle_count,temperature_observations,"
        "heater_observations,temperature_mean_c,temperature_display_offset_c,"
        "heat_percent,quality_flags,"
        "interval_start_us,interval_end_us,pump_strength_percent "
        "FROM shot_samples WHERE shot_id=? "
        "ORDER BY sample_index LIMIT ? OFFSET ?",
        &statement, "prepare shot sample page");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    statement.bind_int(2, limit + 1);
    statement.bind_int64(3, offset);
    while ((rc = statement.step()) == SQLITE_ROW) {
        if (page->count == limit) {
            page->eof = 0;
            break;
        }
        coffee_shot_sample_t *sample = &page->samples[page->count++];
        sample->index = static_cast<uint16_t>(statement.column_int(0));
        sample->cycle_count = static_cast<uint8_t>(statement.column_int(1));
        sample->temperature_observations =
            static_cast<uint8_t>(statement.column_int(2));
        sample->heater_observations =
            static_cast<uint8_t>(statement.column_int(3));
        sample->temperature_valid = statement.column_type(4) != SQLITE_NULL;
        sample->display_offset_valid =
            statement.column_type(5) != SQLITE_NULL;
        sample->heat_valid = statement.column_type(6) != SQLITE_NULL;
        if (sample->temperature_valid)
            sample->temperature_mean_c = static_cast<float>(statement.column_double(4));
        if (sample->display_offset_valid)
            sample->display_offset_c = static_cast<float>(statement.column_double(5));
        if (sample->heat_valid)
            sample->heater_percent = static_cast<float>(statement.column_double(6));
        sample->quality_flags = static_cast<uint32_t>(statement.column_int64(7));
        sample->start_us = static_cast<uint64_t>(statement.column_int64(8));
        sample->end_us = static_cast<uint64_t>(statement.column_int64(9));
        sample->pump_strength_percent_valid =
            statement.column_type(10) != SQLITE_NULL;
        if (sample->pump_strength_percent_valid)
            sample->pump_strength_percent = static_cast<uint8_t>(
                statement.column_int(10));
    }
    if (rc == SQLITE_DONE) page->eof = 1;
    else if (rc != SQLITE_ROW) {
        rc = finish_statement(store, statement, rc, "read shot sample page");
        return rc;
    }
    rc = finish_statement(store, statement, SQLITE_OK, "read shot sample page");
    if (rc != SQLITE_OK) return rc;
    page->next_offset = offset + page->count;
    return SQLITE_OK;
}

extern "C" int coffee_shot_store_thermal_page(
    coffee_shot_store_t *store, const char *id, uint32_t first_index,
    uint32_t offset, uint16_t limit, bool history, coffee_shot_thermal_record_t *rows,
    uint16_t *count, uint8_t *eof) {
    if (!rows || !count || !eof) return SQLITE_RANGE;
    int rc = shot_sample_page_owner(store, id, offset, limit);
    if (rc != SQLITE_OK) return rc;
    *count = 0;
    *eof = 0;
    Statement statement;
    rc = prepare(store,
        "SELECT trace_index,at_us,phase,close_reason,"
        "sensor_temperature_milli_c,display_offset_milli_c,"
        "heater_request_permille,heater_actual_permille,heater_owner_id,"
        "pump_on,valve_on,path_owner_id,reported_output_flow_at_us,"
        "reported_output_flow_cg_s,reported_output_flow_source,"
        "pump_inlet_estimate_at_us,pump_inlet_estimate_milli_g_s,"
        "pump_inlet_estimate_source,water_load_milli_g_s,"
        "water_load_source,lost_before FROM shot_thermal_samples "
        "JOIN shots s ON s.id=shot_id WHERE shot_id=?1 AND trace_index>=?2 "
        // Extraction uses the interval means. History only plots thermal
        // context during heat loading and the observed drip tail. Keep both
        // windows open to all phases so missing phase markers cost no data.
        "AND (?5=0 OR (at_us >= NULLIF(s.requested_monotonic_us,0) "
        "AND at_us < s.start_monotonic_us) OR (at_us >= s.end_monotonic_us "
        "AND (at_us <= s.scale_tail_end_us OR s.scale_tail_reason=?5))) "
        "ORDER BY trace_index LIMIT ?3 OFFSET ?4",
        &statement, "prepare shot thermal context page");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    statement.bind_int64(2, first_index);
    statement.bind_int(3, limit + 1);
    statement.bind_int64(4, offset);
    statement.bind_int(5, history ? COFFEE_SHOT_SCALE_TAIL_OPEN : 0);
    while ((rc = statement.step()) == SQLITE_ROW) {
        if (*count == limit) break;
        coffee_shot_thermal_record_t *record = &rows[(*count)++];
        *record = {};
        record->trace_index = static_cast<uint32_t>(
            statement.column_int64(0));
        record->at_us = static_cast<uint64_t>(
            statement.column_int64(1));
        coffee_shot_thermal_sample_t *sample = &record->sample;
        sample->phase = static_cast<uint8_t>(
            statement.column_int(2));
        sample->close_reason = static_cast<uint8_t>(
            statement.column_int(3));
        sample->sensor_temperature_valid =
            statement.column_type(4) != SQLITE_NULL;
        if (sample->sensor_temperature_valid)
            sample->sensor_temperature_milli_c = statement.column_int(4);
        sample->display_offset_valid =
            statement.column_type(5) != SQLITE_NULL;
        if (sample->display_offset_valid)
            sample->display_offset_milli_c = statement.column_int(5);
        sample->heater_request_valid =
            statement.column_type(6) != SQLITE_NULL;
        if (sample->heater_request_valid)
            sample->heater_request_permille = statement.column_int(6);
        sample->heater_actual_valid =
            statement.column_type(7) != SQLITE_NULL;
        if (sample->heater_actual_valid)
            sample->heater_actual_permille = statement.column_int(7);
        sample->heater_owner_id = static_cast<uint32_t>(
            statement.column_int64(8));
        sample->pump_on = static_cast<uint8_t>(
            statement.column_int(9));
        sample->valve_on = static_cast<uint8_t>(
            statement.column_int(10));
        sample->path_owner_id = static_cast<uint32_t>(
            statement.column_int64(11));
        sample->reported_output_flow_valid =
            statement.column_type(13) != SQLITE_NULL;
        if (statement.column_type(12) != SQLITE_NULL)
            sample->reported_output_flow_at_us = static_cast<uint64_t>(
                statement.column_int64(12));
        if (sample->reported_output_flow_valid)
            sample->reported_output_flow_cg_s = statement.column_int(13);
        sample->reported_output_flow_source = static_cast<uint8_t>(
            statement.column_int(14));
        sample->pump_inlet_estimate_valid =
            statement.column_type(16) != SQLITE_NULL;
        if (statement.column_type(15) != SQLITE_NULL)
            sample->pump_inlet_estimate_at_us = static_cast<uint64_t>(
                statement.column_int64(15));
        if (sample->pump_inlet_estimate_valid)
            sample->pump_inlet_estimate_milli_g_s = statement.column_int(16);
        sample->pump_inlet_estimate_source = static_cast<uint8_t>(
            statement.column_int(17));
        sample->water_load_valid =
            statement.column_type(18) != SQLITE_NULL;
        if (sample->water_load_valid)
            sample->water_load_milli_g_s = statement.column_int(18);
        sample->water_load_source = static_cast<uint8_t>(
            statement.column_int(19));
        sample->lost_before = static_cast<uint32_t>(
            statement.column_int64(20));
    }
    if (rc == SQLITE_DONE) *eof = 1;
    return finish_statement(store, statement,
        rc == SQLITE_DONE || rc == SQLITE_ROW ? SQLITE_OK : rc,
        "read shot thermal context page");
}

extern "C" int coffee_shot_store_scale_event_page(
    coffee_shot_store_t *store, const char *id, uint32_t offset,
    uint16_t limit, coffee_shot_scale_page_t *page) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        page == nullptr || validate_page(offset, limit,
            COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX) != SQLITE_OK) return SQLITE_RANGE;
    memset(page, 0, sizeof(*page));
    Statement statement;
    int rc = prepare(store, "SELECT 1 FROM shots WHERE id=?",
                     &statement, "check scale event owner");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = statement.step();
    if (rc == SQLITE_ROW) rc = SQLITE_OK;
    else if (rc == SQLITE_DONE) rc = SQLITE_NOTFOUND;
    rc = finish_statement(store, statement, rc, "check scale event owner");
    if (rc == SQLITE_NOTFOUND) {
        copy_error(store, "shot does not exist");
        return rc;
    }
    if (rc != SQLITE_OK) return rc;
    rc = prepare(store,
        "SELECT event_sequence,received_monotonic_us,kind,reason,address_type,"
        "address,connection_generation,scale_sequence,weight_cg,"
        "filtered_weight_cg,reported_flow_cg_s,scale_timer_ms,"
        "display_unit_code,battery_percent,smoothing,raw_byte_18,count,"
        "request_id,detail_status,quality_flags,loss_first_monotonic_us,"
        "loss_last_monotonic_us FROM shot_scale_events "
        "WHERE shot_id=? ORDER BY received_monotonic_us,event_sequence "
        "LIMIT ? OFFSET ?",
        &statement, "prepare shot scale event page");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    statement.bind_int(2, limit + 1);
    statement.bind_int64(3, offset);
    while ((rc = statement.step()) == SQLITE_ROW) {
        if (page->count == limit) {
            page->eof = 0;
            break;
        }
        coffee_shot_scale_record_t *record = &page->events[page->count++];
        coffee_shot_scale_event_t *event = &record->event;
        record->event_sequence = static_cast<uint64_t>(
            statement.column_int64(0));
        event->received_us = static_cast<uint64_t>(
            statement.column_int64(1));
        event->kind = static_cast<uint8_t>(statement.column_int(2));
        event->reason = static_cast<uint8_t>(statement.column_int(3));
        event->address_type = static_cast<uint8_t>(statement.column_int(4));
        const void *address = statement.column_blob(5);
        if (statement.column_bytes(5) !=
            static_cast<int>(sizeof(event->address)) || address == nullptr) {
            rc = SQLITE_CORRUPT;
            break;
        }
        memcpy(event->address, address, sizeof(event->address));
        event->generation = static_cast<uint32_t>(
            statement.column_int64(6));
        event->scale_sequence = static_cast<uint32_t>(
            statement.column_int64(7));
        if (event->kind == COFFEE_SHOT_SCALE_SAMPLE) {
            event->weight_cg = statement.column_int(8);
            event->filtered_weight_cg = statement.column_int(9);
            event->reported_flow_cg_s = statement.column_int(10);
            event->scale_timer_ms = static_cast<uint32_t>(
                statement.column_int64(11));
            event->display_unit_code = static_cast<uint8_t>(
                statement.column_int(12));
            event->battery_percent = static_cast<uint8_t>(
                statement.column_int(13));
            event->smoothing = static_cast<uint8_t>(
                statement.column_int(14));
            event->raw_byte_18 = static_cast<uint8_t>(
                statement.column_int(15));
        }
        event->count = static_cast<uint32_t>(statement.column_int64(16));
        event->request_id = static_cast<uint32_t>(
            statement.column_int64(17));
        event->detail_status = statement.column_int(18);
        event->quality_flags = static_cast<uint32_t>(
            statement.column_int64(19));
        if (statement.column_type(20) != SQLITE_NULL)
            event->loss_first_us = static_cast<uint64_t>(
                statement.column_int64(20));
        if (statement.column_type(21) != SQLITE_NULL)
            event->loss_last_us = static_cast<uint64_t>(
                statement.column_int64(21));
    }
    if (rc == SQLITE_DONE) page->eof = 1;
    else if (rc != SQLITE_ROW) {
        rc = finish_statement(store, statement, rc,
                              "read shot scale event page");
        return rc;
    }
    rc = finish_statement(store, statement, SQLITE_OK,
                          "read shot scale event page");
    if (rc != SQLITE_OK) return rc;
    page->next_offset = offset + page->count;
    return SQLITE_OK;
}

extern "C" int coffee_shot_store_pressure_event_page(
    coffee_shot_store_t *store, const char *id, uint32_t offset,
    uint16_t limit, coffee_shot_pressure_page_t *page) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        page == nullptr || validate_page(offset, limit,
            COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX) != SQLITE_OK)
        return SQLITE_RANGE;
    memset(page, 0, sizeof(*page));
    Statement statement;
    int rc = prepare(store, "SELECT 1 FROM shots WHERE id=?",
                     &statement, "check pressure event owner");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = statement.step();
    if (rc == SQLITE_ROW) rc = SQLITE_OK;
    else if (rc == SQLITE_DONE) rc = SQLITE_NOTFOUND;
    rc = finish_statement(store, statement, rc,
                          "check pressure event owner");
    if (rc == SQLITE_NOTFOUND) {
        copy_error(store, "shot does not exist");
        return rc;
    }
    if (rc != SQLITE_OK) return rc;
    rc = prepare(store,
        "SELECT event_sequence,received_monotonic_us,kind,reason,"
        "sensor_generation,sensor_sequence,adc_code,sensor_voltage_uv,"
        "raw_pressure_millibar,filtered_pressure_millibar,pressure_valid,"
        "calibration_version,quality_flags,count,loss_first_monotonic_us,"
        "loss_last_monotonic_us,i2c_operation,i2c_error_code FROM shot_pressure_events "
        "WHERE shot_id=? ORDER BY received_monotonic_us,event_sequence "
        "LIMIT ? OFFSET ?",
        &statement, "prepare shot pressure event page");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    statement.bind_int(2, limit + 1);
    statement.bind_int64(3, offset);
    while ((rc = statement.step()) == SQLITE_ROW) {
        if (page->count == limit) {
            page->eof = 0;
            break;
        }
        coffee_shot_pressure_record_t *record =
            &page->events[page->count++];
        coffee_pressure_event_t *event = &record->event;
        record->event_sequence = static_cast<uint64_t>(
            statement.column_int64(0));
        event->received_us = static_cast<uint64_t>(
            statement.column_int64(1));
        event->kind = static_cast<uint8_t>(statement.column_int(2));
        event->reason = static_cast<uint8_t>(statement.column_int(3));
        event->generation = static_cast<uint32_t>(
            statement.column_int64(4));
        event->sequence = static_cast<uint32_t>(
            statement.column_int64(5));
        if (event->kind == COFFEE_PRESSURE_EVENT_SAMPLE) {
            event->has_sample = 1;
            event->adc_code = static_cast<int16_t>(
                statement.column_int(6));
            event->sensor_voltage_uv = statement.column_int(7);
            event->raw_pressure_millibar = statement.column_int(8);
            if (statement.column_type(9) != SQLITE_NULL) {
                event->has_filtered_pressure = 1;
                event->filtered_pressure_millibar =
                    statement.column_int(9);
            }
            event->pressure_valid = static_cast<uint8_t>(
                statement.column_int(10));
        } else if (event->reason == COFFEE_PRESSURE_REASON_I2C_ERROR) {
            event->i2c_operation = static_cast<uint8_t>(statement.column_int(16));
            event->i2c_error_code = statement.column_int(17);
        }
        event->calibration_version = static_cast<uint16_t>(
            statement.column_int(11));
        event->quality_flags = static_cast<uint32_t>(
            statement.column_int64(12));
        event->count = static_cast<uint32_t>(
            statement.column_int64(13));
        if (statement.column_type(14) != SQLITE_NULL)
            event->loss_first_us = static_cast<uint64_t>(
                statement.column_int64(14));
        if (statement.column_type(15) != SQLITE_NULL)
            event->loss_last_us = static_cast<uint64_t>(
                statement.column_int64(15));
    }
    if (rc == SQLITE_DONE) page->eof = 1;
    else if (rc != SQLITE_ROW) {
        rc = finish_statement(store, statement, rc,
                              "read shot pressure event page");
        return rc;
    }
    rc = finish_statement(store, statement, SQLITE_OK,
                          "read shot pressure event page");
    if (rc != SQLITE_OK) return rc;
    page->next_offset = offset + page->count;
    return SQLITE_OK;
}
