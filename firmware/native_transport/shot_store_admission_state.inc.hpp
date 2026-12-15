ShotAdmissionState *allocate_admission_state() {
#if defined(COFFEE_SHOT_STORE_TESTING)
    if (coffee_shot_store_test_fail_admission_allocation()) return nullptr;
#endif
#if defined(ESP_PLATFORM)
    void *memory = heap_caps_malloc(sizeof(ShotAdmissionState),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    void *memory = malloc(sizeof(ShotAdmissionState));
#endif
    if (memory == nullptr) return nullptr;
    return new (memory) ShotAdmissionState{};
}

void finalize_admission_statements(ShotAdmissionState *state) {
    if (state == nullptr) return;
    sqlite3_stmt **statements[] = {
        &state->sample_insert, &state->thermal_insert_pending,
        &state->thermal_insert_durable, &state->thermal_owner_check,
        &state->thermal_orphan_check,
        &state->thermal_orphan_delete,
        &state->scale_insert,
        &state->pressure_insert, &state->shot_insert, &state->samples_copy,
        &state->durable_sequence, &state->durable_pressure_sequence_update,
        &state->heat_insert, &state->heat_read, &state->heat_invalidate,
        &state->thermal_samples_copy, &state->late_samples_copy,
        &state->pressure_aggregate, &state->scale_aggregate, &state->tail_cadence,
        &state->pending_delete[0], &state->pending_delete[1],
        &state->pending_delete[2], &state->pending_delete[3],
        &state->pending_delete[4],
    };
    for (sqlite3_stmt **statement : statements) {
        if (*statement == nullptr) continue;
        sqlite3_finalize(*statement);
        *statement = nullptr;
    }
}

void release_admission_state(coffee_shot_store_t *store) {
    if (admission(store) == nullptr) return;
    finalize_admission_statements(admission(store));
#if defined(ESP_PLATFORM)
    heap_caps_free(admission(store));
#else
    free(admission(store));
#endif
    store->staging = nullptr;
}

// A failed SQLite call can invalidate the connection while its caller
// still needs the in-flight admission record to finish error handling.
class AdmissionLease {
    coffee_shot_store_t *store;
public:
    explicit AdmissionLease(coffee_shot_store_t *owner) : store(owner) {
        admission(store)->applying = true;
    }
    ~AdmissionLease() {
        admission(store)->applying = false;
        if (!store->ready) release_admission_state(store);
    }
    AdmissionLease(const AdmissionLease &) = delete;
    AdmissionLease &operator=(const AdmissionLease &) = delete;
};
