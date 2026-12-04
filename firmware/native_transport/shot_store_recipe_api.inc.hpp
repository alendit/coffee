extern "C" int coffee_shot_store_recipe_create(
    coffee_shot_store_t *store, const coffee_shot_recipe_input_t *input,
    coffee_shot_recipe_t *result) {
    coffee_shot_recipe_input_t normalized = {};
    if (store == nullptr || !store->ready ||
        !normalize_recipe_input(input, &normalized) ||
        input->expected_revision != 0 || result == nullptr) return SQLITE_MISUSE;
    input = &normalized;
    store->error[0] = '\0';
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    sqlite3_stmt *statement = nullptr;
    rc = prepare(store,
        "INSERT INTO recipes(id,current_revision,archived,is_unspecified)"
        " VALUES(?,1,0,0)", &statement, "prepare recipe creation");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "create recipe");
    bind_text(statement, 1, input->id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "create recipe");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "create recipe");
    rc = insert_revision(store, input, 1);
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "create recipe");
    rc = commit_transaction(store);
    if (rc != SQLITE_OK) return rc;
    return recipe_update_result(store, input->id, 1, result);
}

extern "C" int coffee_shot_store_recipe_revise(
    coffee_shot_store_t *store, const coffee_shot_recipe_input_t *input,
    coffee_shot_recipe_t *result) {
    coffee_shot_recipe_input_t normalized = {};
    if (store == nullptr || !store->ready ||
        !normalize_recipe_input(input, &normalized) ||
        input->expected_revision == 0 || result == nullptr) return SQLITE_MISUSE;
    input = &normalized;
    store->error[0] = '\0';
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    uint32_t current = 0;
    bool archived = false;
    rc = read_current_revision(store, input->id, &current, &archived);
    if (rc != SQLITE_OK) {
        if (rc == SQLITE_NOTFOUND) copy_error(store, "recipe does not exist");
        return rollback_transaction(store, rc, "revise recipe");
    }
    if (archived || current != input->expected_revision) {
        copy_error(store, archived ? "archived recipes cannot be revised" :
                   "recipe revision conflict");
        return rollback_transaction(store, SQLITE_CONSTRAINT, "revise recipe");
    }
    const uint32_t next = current + 1;
    rc = insert_revision(store, input, next);
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "revise recipe");
    sqlite3_stmt *statement = nullptr;
    rc = prepare(store,
        "UPDATE recipes SET current_revision=? WHERE id=? AND current_revision=? AND archived=0",
        &statement, "prepare recipe revision update");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "revise recipe");
    sqlite3_bind_int64(statement, 1, next);
    bind_text(statement, 2, input->id);
    sqlite3_bind_int64(statement, 3, current);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) {
        rc = sqlite3_changes(db(store)) == 1 ? SQLITE_OK : SQLITE_CONSTRAINT;
    }
    rc = finish_statement(store, statement, rc, "update recipe revision");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "revise recipe");
    rc = commit_transaction(store);
    if (rc != SQLITE_OK) return rc;
    return recipe_update_result(store, input->id, next, result);
}

extern "C" int coffee_shot_store_recipe_archive(
    coffee_shot_store_t *store, const char *id, uint32_t expected_revision) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        expected_revision == 0 || strcmp(id, kUnspecifiedId) == 0)
        return SQLITE_MISUSE;
    store->error[0] = '\0';
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    uint32_t current = 0;
    bool archived = false;
    rc = read_current_revision(store, id, &current, &archived);
    if (rc != SQLITE_OK) {
        if (rc == SQLITE_NOTFOUND) copy_error(store, "recipe does not exist");
        return rollback_transaction(store, rc, "archive recipe");
    }
    if (current != expected_revision) {
        copy_error(store, "recipe revision conflict");
        return rollback_transaction(store, SQLITE_CONSTRAINT, "archive recipe");
    }
    if (archived) return commit_transaction(store);
    sqlite3_stmt *statement = nullptr;
    rc = prepare(store,
        "UPDATE recipes SET archived=1 WHERE id=? AND current_revision=?",
        &statement, "prepare recipe archive");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "archive recipe");
    bind_text(statement, 1, id);
    sqlite3_bind_int64(statement, 2, current);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "archive recipe");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "archive recipe");
    rc = prepare(store,
        "UPDATE selected_recipe SET recipe_id='unspecified',revision=1 "
        "WHERE singleton=1 AND recipe_id=?",
        &statement, "prepare archived recipe selection reset");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "archive recipe");
    bind_text(statement, 1, id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "reset archived selection");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "archive recipe");
    return commit_transaction(store);
}

extern "C" int coffee_shot_store_recipe_select(
    coffee_shot_store_t *store, const char *id, uint32_t revision,
    coffee_shot_recipe_t *result) {
    return coffee_shot_store_recipe_select_program(store, id, revision, result, nullptr);
}

extern "C" int coffee_shot_store_recipe_select_program(
    coffee_shot_store_t *store, const char *id, uint32_t revision,
    coffee_shot_recipe_t *result, coffee_profile_program_t *program) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        revision == 0 || result == nullptr) return SQLITE_MISUSE;
    store->error[0] = '\0';
    coffee_shot_recipe_t selected = {};
    int rc = read_recipe_by_revision(store, id, revision, &selected);
    if (rc != SQLITE_OK) {
        if (rc == SQLITE_NOTFOUND) copy_error(store, "recipe revision does not exist");
        return rc;
    }
    if (selected.archived || selected.profile_kind == COFFEE_RECIPE_DRAFT) {
        copy_error(store, selected.archived ? "archived recipe cannot be selected" :
                   "draft recipe cannot be selected");
        return SQLITE_CONSTRAINT;
    }
    if (program != nullptr) {
        rc = coffee_shot_store_recipe_program(store, &selected, program);
        if (rc != SQLITE_OK) return rc;
    }
    rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    sqlite3_stmt *statement = nullptr;
    rc = prepare(store,
        "UPDATE selected_recipe SET recipe_id=?,revision=? WHERE singleton=1",
        &statement, "prepare recipe selection");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "select recipe");
    bind_text(statement, 1, id);
    sqlite3_bind_int64(statement, 2, revision);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE && sqlite3_changes(db(store)) != 1) rc = SQLITE_NOTFOUND;
    else if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "select recipe");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "select recipe");
    rc = commit_transaction(store);
    if (rc == SQLITE_OK) *result = selected;
    return rc;
}

extern "C" int coffee_shot_store_selected_recipe(
    coffee_shot_store_t *store, coffee_shot_recipe_t *result) {
    if (store == nullptr || !store->ready || result == nullptr) return SQLITE_MISUSE;
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT r.id,rr.revision,rr.name,rr.coffee_kind,rr.coffee_beans,"
        "r.is_unspecified,r.archived,rr.coffee_weight_g,rr.grind_number,"
        "rr.grind_letter,rr.target_time_s,rr.target_output_g,"
        "rr.target_temperature_c,rr.pump_strength_percent,"
        "rr.preinfusion_enabled,rr.preinfusion_start_percent,"
        "rr.preinfusion_target_pressure_mbar,rr.bloom_duration_s,rr.profile_kind,rr.stage_count,"
        "rr.pressurized_bloom_duration_s "
        "FROM selected_recipe s JOIN recipes r ON r.id=s.recipe_id "
        "JOIN recipe_revisions rr ON rr.recipe_id=s.recipe_id AND rr.revision=s.revision "
        "WHERE s.singleton=1",
        &statement, "read selected recipe");
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        read_recipe(statement, 0, result, 12, 13, 14, 15, 16, 17, 18, 19, 20);
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_statement(store, statement, rc, "read selected recipe");
}

extern "C" int coffee_shot_store_recipe_detail(
    coffee_shot_store_t *store, const char *id, uint32_t revision,
    coffee_shot_recipe_t *result) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        result == nullptr) return SQLITE_MISUSE;
    if (revision == 0) {
        bool archived = false;
        int rc = read_current_revision(store, id, &revision, &archived);
        if (rc != SQLITE_OK) {
            if (rc == SQLITE_NOTFOUND) copy_error(store, "recipe does not exist");
            return rc;
        }
    }
    int rc = read_recipe_by_revision(store, id, revision, result);
    if (rc == SQLITE_NOTFOUND) copy_error(store, "recipe revision does not exist");
    return rc;
}

extern "C" int coffee_shot_store_recipe_page(
    coffee_shot_store_t *store, uint32_t offset, uint16_t limit,
    bool include_archived, coffee_shot_recipe_page_t *page) {
    return coffee_shot_store_recipe_library(store, offset, limit, include_archived,
                                            true, page);
}

extern "C" int coffee_shot_store_recipe_library(
    coffee_shot_store_t *store, uint32_t offset, uint16_t limit,
    bool include_archived, bool include_drafts, coffee_shot_recipe_page_t *page) {
    if (store == nullptr || !store->ready || page == nullptr ||
        validate_page(offset, limit, COFFEE_RECIPE_PAGE_MAX) != SQLITE_OK)
        return SQLITE_RANGE;
    memset(page, 0, sizeof(*page));
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT r.id,r.current_revision,rr.name,rr.coffee_kind,rr.coffee_beans,"
        "r.is_unspecified,r.archived,rr.coffee_weight_g,rr.grind_number,"
        "rr.grind_letter,rr.target_time_s,rr.target_output_g,"
        "rr.target_temperature_c,rr.pump_strength_percent,"
        "rr.preinfusion_enabled,rr.preinfusion_start_percent,"
        "rr.preinfusion_target_pressure_mbar,rr.bloom_duration_s,rr.profile_kind,rr.stage_count,"
        "rr.pressurized_bloom_duration_s "
        "FROM recipes r JOIN recipe_revisions rr ON rr.recipe_id=r.id "
        "AND rr.revision=r.current_revision WHERE (? OR r.archived=0) AND (? OR rr.profile_kind!=2) "
        "ORDER BY r.id LIMIT ? OFFSET ?",
        &statement, "prepare recipe page");
    if (rc != SQLITE_OK) return rc;
    sqlite3_bind_int(statement, 1, include_archived ? 1 : 0);
    sqlite3_bind_int(statement, 2, include_drafts ? 1 : 0);
    sqlite3_bind_int(statement, 3, limit + 1);
    sqlite3_bind_int64(statement, 4, offset);
    while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
        if (page->count == limit) {
            page->eof = 0;
            break;
        }
        read_recipe(statement, 0, &page->recipes[page->count++],
                    12, 13, 14, 15, 16, 17, 18, 19, 20);
    }
    if (rc == SQLITE_DONE) page->eof = 1;
    else if (rc != SQLITE_ROW) {
        rc = finish_statement(store, statement, rc, "read recipe page");
        return rc;
    }
    rc = finish_statement(store, statement, SQLITE_OK, "read recipe page");
    if (rc != SQLITE_OK) return rc;
    page->next_offset = offset + page->count;
    return SQLITE_OK;
}

static int read_profile_column(coffee_shot_store_t *store, const coffee_shot_recipe_t *recipe,
        const char *sql, void *output, size_t capacity, size_t *length) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store, sql, &statement, "read recipe profile");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, recipe->id);
    sqlite3_bind_int64(statement, 2, recipe->revision);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        const void *bytes = sqlite3_column_blob(statement, 0);
        *length = sqlite3_column_bytes(statement, 0);
        if (*length > capacity) rc = SQLITE_TOOBIG;
        else if (*length == 0 || bytes == nullptr) rc = SQLITE_CORRUPT;
        else {
            memcpy(output, bytes, *length);
            rc = SQLITE_OK;
        }
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_statement(store, statement, rc, "read recipe profile");
}

extern "C" int coffee_shot_store_recipe_program(coffee_shot_store_t *store,
    const coffee_shot_recipe_t *recipe, coffee_profile_program_t *program) {
    memset(program, 0, sizeof(*program));
    if (recipe->profile_kind == COFFEE_RECIPE_VICTORIA) return SQLITE_OK;
    if (recipe->profile_kind != COFFEE_RECIPE_STAGES) return SQLITE_CONSTRAINT;
    size_t length = 0;
    int rc = read_profile_column(store, recipe,
        "SELECT profile_program FROM recipe_revisions WHERE recipe_id=? AND revision=?",
        program, sizeof(*program), &length);
    if (rc == SQLITE_OK && (length != sizeof(*program) ||
        program->stage_count != recipe->stage_count || !coffee_profile_program_valid(program))) {
        copy_error(store, "stored recipe program is invalid");
        return SQLITE_CORRUPT;
    }
    return rc;
}

extern "C" int coffee_shot_store_recipe_profile_text(coffee_shot_store_t *store,
    const coffee_shot_recipe_t *recipe, char *output, size_t capacity, size_t *length) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT chunk_index,content FROM recipe_profile_text_chunks "
        "WHERE recipe_id=? AND revision=? ORDER BY chunk_index",
        &statement, "read recipe profile text");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, recipe->id);
    sqlite3_bind_int64(statement, 2, recipe->revision);
    *length = 0;
    unsigned index = 0;
    while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
        const size_t bytes = sqlite3_column_bytes(statement, 1);
        const void *chunk = sqlite3_column_blob(statement, 1);
        if (bytes == 0 || bytes > COFFEE_RECIPE_PROFILE_TEXT_CHUNK || chunk == nullptr ||
            sqlite3_column_int(statement, 0) != (int)index++) {
            rc = SQLITE_CORRUPT;
            break;
        }
        if (bytes > capacity - *length) {
            rc = SQLITE_TOOBIG;
            break;
        }
        memcpy(output + *length, chunk, bytes);
        *length += bytes;
    }
    if (rc == SQLITE_DONE) rc = *length ? SQLITE_OK : SQLITE_NOTFOUND;
    return finish_statement(store, statement, rc, "read recipe profile text");
}
