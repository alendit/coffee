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

extern "C" void coffee_sql_free(void *memory, bool heap) {
#if defined(ESP_PLATFORM)
    (void)heap;
    heap_caps_free(memory);
#else
    // The host reserves the SQLite heap statically.
    if (!heap) free(memory);
#endif
}

class AdmissionLease {
    coffee_shot_store_t *store;
public:
    explicit AdmissionLease(coffee_shot_store_t *owner) : store(owner) {}
    ~AdmissionLease() {
        coffee_db_return(storage_task_id(), store);
    }
    AdmissionLease(const AdmissionLease &) = delete;
    AdmissionLease &operator=(const AdmissionLease &) = delete;
};
