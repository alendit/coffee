extern "C" bool coffee_shot_event_has_minimum_duration(
    const coffee_shot_event_t *event) {
    return shot_event_proves_minimum_duration(event);
}

extern "C" int coffee_shot_store_apply_event(
    coffee_shot_store_t *store, const coffee_shot_event_t *event) {
    if (store == nullptr || !store->ready || event == nullptr)
        return SQLITE_MISUSE;
    if (admission(store) == nullptr)
        return COFFEE_SHOT_STORE_ADMISSION_DROPPED;
    if (admission(store)->applying) return SQLITE_BUSY;
    AdmissionLease lease(store);
    ShotAdmissionState *state = admission(store);
    if (event->type == COFFEE_SHOT_EVENT_START) {
        store->error[0] = '\0';
        if (event->sequence != 1 ||
            event->start.start_monotonic_us != event->event_at_us ||
            !valid_start(&event->start)) return SQLITE_MISUSE;
        if (admission_has_tombstone(state, event->start.id)) return SQLITE_OK;
        if (state->phase != kAdmissionIdle &&
            strcmp(admission_start_data(state)->id, event->start.id) == 0)
            return SQLITE_CONSTRAINT;
        const bool superseded = state->phase != kAdmissionIdle;
        if (superseded) {
            const int clear_rc = admission_clear_current(store, state, true);
            if (clear_rc != SQLITE_OK) return clear_rc;
        }
        admission_begin(state, event);
        return superseded ? COFFEE_SHOT_STORE_ADMISSION_DROPPED : SQLITE_OK;
    }

    if (event->type == COFFEE_SHOT_EVENT_DISCARD) {
        if (!valid_start(&event->start) ||
            event->event_at_us < event->start.start_monotonic_us ||
            event->event_at_us > static_cast<uint64_t>(INT64_MAX))
            return SQLITE_MISUSE;
        if (admission_has_tombstone(state, event->start.id)) {
            int rc = clear_pending_rows(store, event->start.id);
            if (rc == SQLITE_OK && state->phase == kAdmissionIdle)
                rc = flush_admission_transaction(store);
            if (rc != SQLITE_OK) return rc;
            return delete_orphan_thermal_rows(store, event->start.id);
        }
        if (state->phase != kAdmissionIdle &&
            admission_same_start(*admission_start_data(state), event->start)) {
            const int rc = admission_discard_current(store, state);
            return rc == SQLITE_OK ?
                delete_orphan_thermal_rows(store, event->start.id) : rc;
        } else {
            // A queued START for this identity must remain discarded even if
            // the store owner sees DISCARD before it sees that START.
            admission_add_tombstone(state, event->start.id);
            int rc = clear_pending_rows(store, event->start.id);
            if (rc == SQLITE_OK && state->phase == kAdmissionIdle)
                rc = flush_admission_transaction(store);
            if (rc != SQLITE_OK) return rc;
        }
        return delete_orphan_thermal_rows(store, event->start.id);
    }

    if (event->type == COFFEE_SHOT_EVENT_THERMAL)
        return apply_thermal_event(store, state, event);
    if (event->type == COFFEE_SHOT_EVENT_PROFILE) {
        if (state->phase == kAdmissionPending && admission_event_matches(state, event) &&
            state->profile_trace_count < COFFEE_RECIPE_PROFILE_TRACE_ENTRIES) {
            state->profile_trace[state->profile_trace_count++] = event->profile;
        }
        return SQLITE_OK;
    }

    if (!valid_start(&event->start)) return SQLITE_MISUSE;
    const bool pressure_admitted = event->type == COFFEE_SHOT_EVENT_PRESSURE &&
        state->phase == kAdmissionPending &&
        admission_event_matches(state, event);
    if (event->type == COFFEE_SHOT_EVENT_PRESSURE && !pressure_admitted) {
        const int pressure_rc = apply_late_pressure_event(store, event);
        if (pressure_rc == SQLITE_NOTFOUND) {
            // The shot did not qualify for durable history (or has been
            // pruned); retain the existing machine-only admission policy.
            store->error[0] = '\0';
            return SQLITE_OK;
        }
        return pressure_rc;
    }
    if (admission_has_tombstone(state, event->start.id)) return SQLITE_OK;
    if (state->phase == kAdmissionIdle) {
        admission_add_tombstone(state, event->start.id);
        return SQLITE_OK;
    }
    if (!admission_event_matches(state, event)) {
        if (strcmp(admission_start_data(state)->id, event->start.id) == 0) {
            const int clear_rc = admission_clear_current(store, state, true);
            if (clear_rc != SQLITE_OK) return clear_rc;
            return COFFEE_SHOT_STORE_ADMISSION_DROPPED;
        }
        admission_add_tombstone(state, event->start.id);
        return SQLITE_OK;
    }
    if (state->phase != kAdmissionPending) return SQLITE_OK;

    if (event->event_at_us <
            admission_start_data(state)->start_monotonic_us ||
        event->event_at_us > static_cast<uint64_t>(INT64_MAX))
        return SQLITE_MISUSE;
    const bool qualifies = shot_event_proves_minimum_duration(event);
    if (event->type == COFFEE_SHOT_EVENT_TERMINAL && !qualifies &&
        !state->minimum_duration_observed) {
        const int clear_rc = admission_clear_current(store, state, true);
        if (clear_rc != SQLITE_OK) return clear_rc;
        return SQLITE_OK;
    }
    if (qualifies) state->minimum_duration_observed = 1;
    int rc = apply_pending_event(store, state, event);
    if (rc != SQLITE_OK) {
        (void)admission_clear_current(store, state, true);
        return rc;
    }
    const bool finalizes = admission_event_finalizes(event);
    if (!finalizes) return SQLITE_OK;
    coffee_sqlite_vfs_error_scope_begin();
    const int finalize_rc = admission_finalize(store, state);
    coffee_sqlite_vfs_error_scope_end();
    return finalize_rc;
}

extern "C" int coffee_shot_store_flow_debug_write(
    coffee_shot_store_t *store,
    const coffee_pump_flow_debug_slot_t *slot) {
    if (store == nullptr || !store->ready || slot == nullptr ||
        slot->state != COFFEE_PUMP_FLOW_DEBUG_SLOT_READY ||
        !slot->end_snapshot_valid ||
        slot->decision_count > COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT ||
        slot->command_count > COFFEE_PUMP_FLOW_DEBUG_COMMANDS_PER_SLOT ||
        slot->start_snapshot.format_version !=
            COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION ||
        slot->end_snapshot.format_version !=
            COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION ||
        slot->start_snapshot.shot_id[0] == '\0' ||
        strcmp(slot->start_snapshot.shot_id,
               slot->end_snapshot.shot_id) != 0) return SQLITE_MISUSE;

    const char *shot_id = slot->start_snapshot.shot_id;
    int64_t previous_sequence = 0;
    uint8_t status = 0;
    bool contiguous = false;
    bool has_end = false;
    uint64_t shot_start_us = 0;
    uint64_t shot_end_us = 0;
    int rc = read_shot_sequence(store, shot_id, &previous_sequence, &status,
        &contiguous, &has_end, &shot_start_us, &shot_end_us, nullptr, nullptr);
    if (rc == SQLITE_NOTFOUND) {
        if (admission(store) != nullptr &&
            admission(store)->phase == kAdmissionPending &&
            strcmp(admission_start_data(admission(store))->id, shot_id) == 0) {
            store->error[0] = '\0';
            return SQLITE_BUSY;
        }
        store->error[0] = '\0';
        return SQLITE_NOTFOUND;
    }
    if (rc != SQLITE_OK) return rc;
    if (!has_end || shot_end_us == 0 || status == COFFEE_SHOT_ACTIVE)
        return SQLITE_BUSY;
    (void)contiguous;
    (void)shot_start_us;

    rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    sqlite3_stmt *statement = nullptr;
    rc = prepare(store,
        "INSERT INTO main.shot_flow_debug_events(shot_id,event_sequence,"
        "event_at_us,kind,format_version,payload) VALUES(?,?,?,?,?,?)",
        &statement, "prepare flow debug batch insert");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "prepare flow debug batch");

    coffee_pump_flow_debug_snapshot_wire_t start =
        flow_debug_snapshot_wire(&slot->start_snapshot, 0U, 0U);
    rc = write_flow_debug_payload(store, statement, shot_id, 0U,
        slot->start_snapshot.captured_us,
        COFFEE_PUMP_FLOW_DEBUG_ROW_START_SNAPSHOT, &start, sizeof(start));

    uint32_t decision_index = 0U;
    uint32_t command_index = 0U;
    while (rc == SQLITE_OK && (decision_index < slot->decision_count ||
            command_index < slot->command_count)) {
        const bool choose_decision = command_index >= slot->command_count ||
            (decision_index < slot->decision_count &&
             slot->decisions[decision_index].sequence <
                 slot->commands[command_index].sequence);
        if (choose_decision) {
            const coffee_pump_flow_debug_decision_t &record =
                slot->decisions[decision_index++];
            const coffee_pump_flow_debug_decision_wire_t wire =
                flow_debug_decision_wire(&record);
            rc = write_flow_debug_payload(store, statement, shot_id,
                record.sequence, record.decision_us,
                COFFEE_PUMP_FLOW_DEBUG_ROW_DECISION, &wire,
                (record.flags & COFFEE_PUMP_FLOW_DEBUG_STAGED) ? sizeof(wire) :
                    offsetof(coffee_pump_flow_debug_decision_wire_t, stage));
        } else {
            const coffee_pump_flow_debug_command_t &record =
                slot->commands[command_index++];
            const coffee_pump_flow_debug_command_wire_t wire =
                flow_debug_command_wire(&record);
            rc = write_flow_debug_payload(store, statement, shot_id,
                record.sequence, record.finished_us,
                COFFEE_PUMP_FLOW_DEBUG_ROW_COMMAND, &wire, sizeof(wire));
        }
    }
    if (rc == SQLITE_OK) {
        coffee_pump_flow_debug_snapshot_wire_t finish =
            flow_debug_snapshot_wire(&slot->end_snapshot,
                slot->dropped_decisions, slot->dropped_commands);
        const uint64_t final_sequence = slot->next_sequence;
        rc = write_flow_debug_payload(store, statement, shot_id,
            final_sequence, slot->end_snapshot.captured_us,
            COFFEE_PUMP_FLOW_DEBUG_ROW_END_SNAPSHOT,
            &finish, sizeof(finish));
    }
    const int finalize_rc = sqlite3_finalize(statement);
    if (rc == SQLITE_OK && finalize_rc != SQLITE_OK) rc = finalize_rc;
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "write flow debug batch");
    return commit_transaction(store);
}

extern "C" int coffee_shot_store_flow_debug_page(
    coffee_shot_store_t *store, const char *id, uint32_t offset,
    uint16_t limit, coffee_pump_flow_debug_page_t *page) {
    if (store == nullptr || !store->ready || !valid_entity_id(id) ||
        page == nullptr || validate_page(offset, limit,
            COFFEE_PUMP_FLOW_DEBUG_PAGE_MAX) != SQLITE_OK) return SQLITE_RANGE;
    memset(page, 0, sizeof(*page));
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store, "SELECT 1 FROM shots WHERE id=?",
                     &statement, "check flow debug owner");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) rc = SQLITE_OK;
    else if (rc == SQLITE_DONE) rc = SQLITE_NOTFOUND;
    rc = finish_statement(store, statement, rc, "check flow debug owner");
    if (rc != SQLITE_OK) return rc;

    rc = prepare(store,
        "SELECT event_sequence,event_at_us,kind,format_version,payload "
        "FROM shot_flow_debug_events WHERE shot_id=? "
        "ORDER BY event_sequence LIMIT ? OFFSET ?",
        &statement, "prepare shot flow debug page");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    sqlite3_bind_int(statement, 2, limit + 1);
    sqlite3_bind_int64(statement, 3, offset);
    while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
        if (page->count == limit) {
            page->eof = 0U;
            break;
        }
        coffee_pump_flow_debug_page_record_t *record =
            &page->records[page->count];
        const int payload_length = sqlite3_column_bytes(statement, 4);
        const void *payload = sqlite3_column_blob(statement, 4);
        if (payload_length <= 0 || static_cast<unsigned>(payload_length) >
                COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX || payload == nullptr ||
            sqlite3_column_int(statement, 3) !=
                COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION) {
            rc = SQLITE_CORRUPT;
            break;
        }
        record->sequence = static_cast<uint64_t>(
            sqlite3_column_int64(statement, 0));
        record->at_us = static_cast<uint64_t>(
            sqlite3_column_int64(statement, 1));
        record->kind = static_cast<uint8_t>(sqlite3_column_int(statement, 2));
        record->format_version = static_cast<uint8_t>(
            sqlite3_column_int(statement, 3));
        record->payload_length = static_cast<uint16_t>(payload_length);
        memcpy(record->payload, payload, static_cast<size_t>(payload_length));
        ++page->count;
    }
    if (rc == SQLITE_DONE) page->eof = 1U;
    else if (rc != SQLITE_ROW) {
        rc = finish_statement(store, statement, rc,
                              "read shot flow debug page");
        return rc;
    }
    rc = finish_statement(store, statement, SQLITE_OK,
                          "read shot flow debug page");
    if (rc != SQLITE_OK) return rc;
    page->next_offset = offset + page->count;
    return SQLITE_OK;
}

extern "C" int coffee_shot_store_apply_loss(
    coffee_shot_store_t *store, const coffee_shot_loss_t *loss) {
    if (store == nullptr || !store->ready || loss == nullptr ||
        !valid_start(&loss->start) ||
        loss->failed_at_us > static_cast<uint64_t>(INT64_MAX))
        return SQLITE_MISUSE;
    if (admission(store) == nullptr)
        return COFFEE_SHOT_STORE_ADMISSION_DROPPED;
    if (admission(store)->applying) return SQLITE_BUSY;
    AdmissionLease lease(store);
    ShotAdmissionState *state = admission(store);
    const bool matching = state->phase != kAdmissionIdle &&
        strcmp(admission_start_data(state)->id, loss->start.id) == 0;
    if (matching) {
        const int rc = admission_clear_current(store, state, true);
        if (rc != SQLITE_OK) return rc;
    }
    else admission_add_tombstone(state, loss->start.id);
    return COFFEE_SHOT_STORE_ADMISSION_DROPPED;
}
