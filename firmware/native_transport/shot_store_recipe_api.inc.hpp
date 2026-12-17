extern "C" int coffee_shot_store_recipe_create(
    coffee_shot_store_t *store, const coffee_shot_recipe_input_t *input,
    coffee_shot_recipe_t *result) {
    coffee_shot_recipe_input_t normalized = {};
    if (store == nullptr || !store->ready ||
        !normalize_recipe_input(input, &normalized) ||
        input->expected_revision != 0 || result == nullptr) return SQLITE_MISUSE;
    input = &normalized;
    store->error[0] = '\0';
    int rc = run_transaction(store, COFFEE_DB_BEGIN);
    if (rc != SQLITE_OK) return rc;
    Statement statement;
    rc = prepare(store,
        "INSERT INTO recipes(id,current_revision,archived,is_unspecified)"
        " VALUES(?,1,0,0)", &statement, "prepare recipe creation");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    bind_text(statement, 1, input->id);
    rc = statement.step();
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "create recipe");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    rc = insert_revision(store, input, 1);
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    rc = run_transaction(store, COFFEE_DB_COMMIT);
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
    int rc = run_transaction(store, COFFEE_DB_BEGIN);
    if (rc != SQLITE_OK) return rc;
    uint32_t current = 0;
    bool archived = false;
    rc = read_current_revision(store, input->id, &current, &archived);
    if (rc != SQLITE_OK) {
        if (rc == SQLITE_NOTFOUND) copy_error(store, "recipe does not exist");
        return run_transaction(store, COFFEE_DB_ABORT, rc);
    }
    if (archived || current != input->expected_revision) {
        copy_error(store, archived ? "archived recipes cannot be revised" :
                   "recipe revision conflict");
        return run_transaction(store, COFFEE_DB_ABORT, SQLITE_CONSTRAINT);
    }
    const uint32_t next = current + 1;
    rc = insert_revision(store, input, next);
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    Statement statement;
    rc = prepare(store,
        "UPDATE recipes SET current_revision=? WHERE id=? AND current_revision=? AND archived=0",
        &statement, "prepare recipe revision update");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    statement.bind_int64(1, next);
    bind_text(statement, 2, input->id);
    statement.bind_int64(3, current);
    rc = statement.step();
    if (rc == SQLITE_DONE) {
        rc = coffee_db_changes(storage_task_id(), store) == 1 ? SQLITE_OK : SQLITE_CONSTRAINT;
    }
    rc = finish_statement(store, statement, rc, "update recipe revision");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    rc = run_transaction(store, COFFEE_DB_COMMIT);
    if (rc != SQLITE_OK) return rc;
    return recipe_update_result(store, input->id, next, result);
}

extern "C" int coffee_shot_store_recipe_archive(
    coffee_shot_store_t *store, const char *id, uint32_t expected_revision) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        expected_revision == 0 || strcmp(id, kUnspecifiedId) == 0)
        return SQLITE_MISUSE;
    store->error[0] = '\0';
    int rc = run_transaction(store, COFFEE_DB_BEGIN);
    if (rc != SQLITE_OK) return rc;
    uint32_t current = 0;
    bool archived = false;
    rc = read_current_revision(store, id, &current, &archived);
    if (rc != SQLITE_OK) {
        if (rc == SQLITE_NOTFOUND) copy_error(store, "recipe does not exist");
        return run_transaction(store, COFFEE_DB_ABORT, rc);
    }
    if (current != expected_revision) {
        copy_error(store, "recipe revision conflict");
        return run_transaction(store, COFFEE_DB_ABORT, SQLITE_CONSTRAINT);
    }
    if (archived) return run_transaction(store, COFFEE_DB_COMMIT);
    Statement statement;
    rc = prepare(store,
        "UPDATE recipes SET archived=1 WHERE id=? AND current_revision=?",
        &statement, "prepare recipe archive");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    bind_text(statement, 1, id);
    statement.bind_int64(2, current);
    rc = statement.step();
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "archive recipe");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    rc = prepare(store,
        "UPDATE selected_recipe SET recipe_id='unspecified',revision=1 "
        "WHERE singleton=1 AND recipe_id=?",
        &statement, "prepare archived recipe selection reset");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    bind_text(statement, 1, id);
    rc = statement.step();
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "reset archived selection");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    return run_transaction(store, COFFEE_DB_COMMIT);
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
    rc = run_transaction(store, COFFEE_DB_BEGIN);
    if (rc != SQLITE_OK) return rc;
    Statement statement;
    rc = prepare(store,
        "UPDATE selected_recipe SET recipe_id=?,revision=? WHERE singleton=1",
        &statement, "prepare recipe selection");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    bind_text(statement, 1, id);
    statement.bind_int64(2, revision);
    rc = statement.step();
    if (rc == SQLITE_DONE && coffee_db_changes(storage_task_id(), store) != 1) rc = SQLITE_NOTFOUND;
    else if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "select recipe");
    if (rc != SQLITE_OK) return run_transaction(store, COFFEE_DB_ABORT, rc);
    rc = run_transaction(store, COFFEE_DB_COMMIT);
    if (rc == SQLITE_OK) *result = selected;
    return rc;
}

extern "C" int coffee_shot_store_selected_recipe(
    coffee_shot_store_t *store, coffee_shot_recipe_t *result) {
    if (store == nullptr || !store->ready || result == nullptr) return SQLITE_MISUSE;
    Statement statement;
    int rc = prepare(store,
        "SELECT " COFFEE_RECIPE_FIELDS " "
        "FROM selected_recipe s JOIN recipes r ON r.id=s.recipe_id "
        "JOIN recipe_revisions rr ON rr.recipe_id=s.recipe_id AND rr.revision=s.revision "
        "WHERE s.singleton=1",
        &statement, "read selected recipe");
    if (rc != SQLITE_OK) return rc;
    rc = statement.step();
    if (rc == SQLITE_ROW) {
        read_recipe(statement, 0, result);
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
    Statement statement;
    int rc = prepare(store,
        "SELECT " COFFEE_RECIPE_FIELDS " "
        "FROM recipes r JOIN recipe_revisions rr ON rr.recipe_id=r.id "
        "AND rr.revision=r.current_revision WHERE (? OR r.archived=0) AND (? OR rr.profile_kind!=2) "
        "ORDER BY r.id LIMIT ? OFFSET ?",
        &statement, "prepare recipe page");
    if (rc != SQLITE_OK) return rc;
    statement.bind_int(1, include_archived ? 1 : 0);
    statement.bind_int(2, include_drafts ? 1 : 0);
    statement.bind_int(3, limit + 1);
    statement.bind_int64(4, offset);
    while ((rc = statement.step()) == SQLITE_ROW) {
        if (page->count == limit) {
            page->eof = 0;
            break;
        }
        read_recipe(statement, 0, &page->recipes[page->count++]);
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
    Statement statement;
    int rc = prepare(store, sql, &statement, "read recipe profile");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, recipe->id);
    statement.bind_int64(2, recipe->revision);
    rc = statement.step();
    if (rc == SQLITE_ROW) {
        const void *bytes = statement.column_blob(0);
        *length = statement.column_bytes(0);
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
    if (rc == SQLITE_OK) {
        const bool legacy_v1 = length == COFFEE_RECIPE_PROFILE_V1_SIZE &&
            program->version == COFFEE_RECIPE_PROFILE_V1_VERSION;
        const bool current_v2 = length == sizeof(*program) &&
            program->version == COFFEE_RECIPE_PROFILE_VERSION;
        if (legacy_v1) program->version = COFFEE_RECIPE_PROFILE_VERSION;
        if ((!legacy_v1 && !current_v2) ||
            program->stage_count != recipe->stage_count ||
            !coffee_profile_program_valid(program)) {
            copy_error(store, "stored recipe program is invalid");
            return SQLITE_CORRUPT;
        }
    }
    return rc;
}

extern "C" int coffee_shot_store_recipe_profile_text(coffee_shot_store_t *store,
    const coffee_shot_recipe_t *recipe, char *output, size_t capacity, size_t *length) {
    Statement statement;
    int rc = prepare(store,
        "SELECT chunk_index,content FROM recipe_profile_text_chunks "
        "WHERE recipe_id=? AND revision=? ORDER BY chunk_index",
        &statement, "read recipe profile text");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, recipe->id);
    statement.bind_int64(2, recipe->revision);
    *length = 0;
    unsigned index = 0;
    while ((rc = statement.step()) == SQLITE_ROW) {
        const size_t bytes = statement.column_bytes(1);
        const void *chunk = statement.column_blob(1);
        if (bytes == 0 || bytes > COFFEE_RECIPE_PROFILE_TEXT_CHUNK || chunk == nullptr ||
            statement.column_int(0) != (int)index++) {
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
