// Only the item arrays go in PSRAM. FreeRTOS can access the control blocks
// while the flash cache is disabled, so they live in internal RAM for life.
DRAM_ATTR StaticQueue_t telemetry_control = {};
DRAM_ATTR StaticQueue_t event_control = {};
DRAM_ATTR StaticQueue_t job_control = {};

struct StartupQueue {
    QueueHandle_t handle = nullptr;
    uint8_t *items = nullptr;

    bool create(StaticQueue_t &control, size_t count, size_t size,
                const char *buffer_stage, const char *queue_stage) {
        const auto before = internal_heap_sample();
        items = static_cast<uint8_t *>(heap_caps_malloc(
            count * size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (items) handle = xQueueCreateStatic(count, size, items, &control);
        if (handle) return true;
        record_data_plane_start_allocation_failure(
            items ? queue_stage : buffer_stage, before, internal_heap_sample());
        return false;
    }

    void discard() {
        if (handle) vQueueDelete(handle);
        if (items) heap_caps_free(items);
    }
};

// Until the first worker starts, a failed boot owns and rolls back everything
// it allocated. Running tasks keep their queues even if a later task fails.
struct WorkerStartup {
    bool storage_running = false;
    StartupQueue captures, events, jobs;
    QueueHandle_t logs = nullptr;
    QueueHandle_t ota = nullptr;
    ShotStorage *shots = nullptr;
    BrewPumpDecisionScratch *brew = nullptr;
    TelemetryState *telemetry = nullptr;

    WorkerStartup() = default;
    WorkerStartup(const WorkerStartup &) = delete;
    WorkerStartup &operator=(const WorkerStartup &) = delete;

    ~WorkerStartup() {
        if (telemetry) {
            telemetry->~TelemetryState();
            heap_caps_free(telemetry);
        }
        if (brew) {
            brew->~BrewPumpDecisionScratch();
            heap_caps_free(brew);
        }
        if (storage_running) return;
        captures.discard();
        events.discard();
        jobs.discard();
        if (logs) vQueueDelete(logs);
        if (ota) vQueueDelete(ota);
        if (shots) {
            if (shots->json) heap_caps_free(shots->json);
            heap_caps_free(shots);
        }
    }

    bool prepare() {
        if (!captures.create(telemetry_control, kCaptureQueueDepth, sizeof(TelemetryInput),
                             "telemetry PSRAM buffer", "telemetry static queue") ||
            !events.create(event_control, kShotEventQueueDepth, sizeof(coffee_shot_event_t),
                           "shot event PSRAM buffer", "shot event static queue") ||
            !jobs.create(job_control, kShotJobQueueDepth, sizeof(coffee_shot_request_t),
                         "shot job queue", "shot job queue")) return false;
        auto before = internal_heap_sample();
        logs = xQueueCreate(kLogRequestQueueDepth, sizeof(LogRequest));
        if (!logs) return failure("storage log queue", before);
        before = internal_heap_sample();
        ota = xQueueCreate(kOtaQueueDepth, sizeof(OtaCommand));
        if (!ota) return failure("OTA queue", before);
        coffee_startup_diagnostics_checkpoint(
            "startup_queues_ready", "main", "ok", nullptr);
        coffee_startup_diagnostics_checkpoint(
            "shot_query_buffers_enter", "main", "enter", nullptr);
        before = internal_heap_sample();
        void *storage = heap_caps_malloc(sizeof(ShotStorage), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!storage) return failure("shot query PSRAM buffers", before);
        shots = new (storage) ShotStorage{};
        shots->json = static_cast<char *>(heap_caps_malloc(
            kShotJobJsonBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!shots->json) return failure("shot query PSRAM buffers", before);
        coffee_startup_diagnostics_checkpoint(
            "shot_query_buffers_ready", "main", "ok", nullptr);
        before = internal_heap_sample();
        storage = heap_caps_malloc(sizeof(BrewPumpDecisionScratch),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!storage) return failure("brew pump decision scratch PSRAM", before);
        brew = new (storage) BrewPumpDecisionScratch{};
        before = internal_heap_sample();
        storage = heap_caps_malloc(sizeof(TelemetryState),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!storage) return failure("telemetry state PSRAM", before);
        telemetry = new (storage) TelemetryState{};
        return true;
    }

    static bool failure(const char *stage, const InternalHeapSample &before) {
        record_data_plane_start_allocation_failure(stage, before, internal_heap_sample());
        return false;
    }
};
