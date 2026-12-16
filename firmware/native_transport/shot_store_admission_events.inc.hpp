int begin_pending_transaction(coffee_shot_store_t *store,
                              ShotAdmissionState *state) {
    if (state == nullptr) return SQLITE_MISUSE;
    if (coffee_db_event(store->session, COFFEE_DB_PENDING)) return SQLITE_OK;
    const int rc = exec_sql(store, "BEGIN", "begin TEMP shot readings");
    coffee_db_event(store->session, COFFEE_DB_BATCH, rc);
    return rc;
}

int admission_validate_start(coffee_shot_store_t *store,
                             const coffee_shot_start_t *start) {
    coffee_shot_recipe_t recipe = {};
    int rc = read_recipe_by_revision(store, start->recipe_id,
        start->recipe_revision, &recipe);
    if (rc == SQLITE_NOTFOUND) {
        copy_error(store, "shot references an unknown recipe revision");
        return SQLITE_CONSTRAINT;
    }
    if (rc != SQLITE_OK) return rc;
    int64_t previous_sequence = 0;
    uint8_t status = 0;
    bool contiguous = false;
    bool has_end = false;
    rc = read_shot_sequence(store, start->id, &previous_sequence,
        &status, &contiguous, &has_end, nullptr, nullptr, nullptr, nullptr);
    if (rc == SQLITE_OK) {
        copy_error(store, "shot ID already exists");
        return SQLITE_CONSTRAINT;
    }
    return rc == SQLITE_NOTFOUND ? SQLITE_OK : rc;
}

__attribute__((noinline))
int admission_clear_current(coffee_shot_store_t *store,
                            const ShotAdmissionState *state) {
    int rc = flush_admission_transaction(store);
    if (rc == SQLITE_OK && db(store) != nullptr)
        rc = clear_pending_rows(store, state->row.start.id);
    return rc;
}

// The read and append share one short transaction. Rust checks the
// returned durable sequence and observation window between the two.
__attribute__((noinline))
int read_late_pressure_owner(coffee_shot_store_t *store,
                             const coffee_shot_event_t *event,
                             coffee_sql_receipt_t &reply) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    bool contiguous = false, has_end = false;
    rc = read_shot_sequence(store, event->start.id, &reply.previous_sequence,
        &reply.status, &contiguous, &has_end, &reply.start_us, &reply.end_us,
        &reply.tail_reason, &reply.tail_end_us);
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "read late pressure shot");
    reply.has_end = has_end;
    reply.contiguous = contiguous;
    return SQLITE_OK;
}

__attribute__((noinline))
int apply_late_pressure_event(coffee_shot_store_t *store,
                              const coffee_shot_event_t *event,
                              const coffee_sql_receipt_t &reply) {
    int rc = insert_pressure_event(store, event, reply.flags);
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, admission(store)->late_samples_copy,
                                     event->start.id,
                                     "copy late pressure machine intervals");
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store,
            admission(store)->pressure_aggregate, event->start.id,
            "aggregate late pressure history");
    if (rc == SQLITE_OK)
        rc = update_durable_pressure_event_sequence(store, event, reply.contiguous);
    if (rc == SQLITE_OK) rc = clear_pending_rows(store, event->start.id);
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "store late pressure event");
    return commit_transaction(store);
}

__attribute__((noinline))
int admission_finalize(coffee_shot_store_t *store,
                       ShotAdmissionState *state,
                       coffee_sql_receipt_t &reply) {
    const char *shot_id = state->row.start.id;
    int rc = flush_admission_transaction(store);
    if (rc != SQLITE_OK) {
        reply.cleared = 1;
        return rc;
    }
    rc = admission_validate_start(store, &state->row.start);
    if (rc == SQLITE_OK) rc = begin_transaction(store);
    if (rc != SQLITE_OK) {
        reply.cleared = admission_clear_current(store, state) == SQLITE_OK;
        return rc;
    }
    rc = insert_completed_shot(store, state->row);
    if (rc == SQLITE_OK) rc = apply_heat_corrections(store, state->row);
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, state->samples_copy, shot_id,
                                     "copy staged machine intervals");
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, state->thermal_samples_copy,
                                     shot_id,
                                     "copy staged thermal context");
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, state->pressure_aggregate, shot_id,
                                     "aggregate pressure history");
    uint64_t tail_cadence = 0;
    if (rc == SQLITE_OK) rc = read_tail_cadence(store, shot_id, &tail_cadence);
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot_cadence(store, state->scale_aggregate,
            shot_id, tail_cadence, "aggregate scale history");
    if (rc != SQLITE_OK) {
        if (store->ready && db(store) != nullptr &&
            !sqlite3_get_autocommit(db(store)))
            (void)rollback_transaction(store, rc, "finalize staged shot");
        reply.cleared = admission_clear_current(store, state) == SQLITE_OK;
        return rc;
    }
    rc = commit_transaction(store);
    if (rc != SQLITE_OK) {
        reply.cleared = admission_clear_current(store, state) == SQLITE_OK;
        return rc;
    }
    rc = clear_pending_rows(store, shot_id);
    if (rc != SQLITE_OK) {
        reply.cleared = admission_clear_current(store, state) == SQLITE_OK;
        return rc;
    }
    reply.cleared = 1;
    return rc;
}

__attribute__((noinline))
int apply_thermal_event(coffee_shot_store_t *store,
                        ShotAdmissionState *state,
                        const coffee_shot_event_t *event, bool pending) {
    if (pending) {
        int rc = begin_pending_transaction(store, state);
        if (rc != SQLITE_OK) return rc;
        rc = insert_thermal_sample(store, event, true);
        if (rc != SQLITE_OK)
            return rollback_transaction(store, rc,
                                        "stage thermal context");
        return SQLITE_OK;
    }

    int rc = SQLITE_OK;
    const Statement &owner = state->thermal_owner_check;
    rc = reset_cached_statement(store, owner,
                                    "reset thermal shot owner lookup");
    if (rc != SQLITE_OK) return rc;
    bind_text(owner, 1, event->start.id);
    rc = owner.step();
    bool durable = false;
    if (rc == SQLITE_ROW) {
        durable = true;
        rc = SQLITE_DONE;
    } else if (rc != SQLITE_DONE) {
        return finish_cached_statement(store, owner, rc,
                                       "read thermal shot owner");
    }
    rc = finish_cached_statement(store, owner, rc,
                                 "read thermal shot owner");
    if (rc != SQLITE_OK || !durable) return rc;

    rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = insert_thermal_sample(store, event, false);
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "append optional thermal context");
    return commit_transaction(store);
}
