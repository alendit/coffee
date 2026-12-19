// Only the item arrays go in PSRAM. FreeRTOS can access the control blocks
// while the flash cache is disabled, so they live in internal RAM for life.
DRAM_ATTR StaticQueue_t telemetry_control = {};
DRAM_ATTR StaticQueue_t event_control = {};
DRAM_ATTR StaticQueue_t job_control = {};

template<class T>
static T *boot_construct() {
    void *p = heap_caps_malloc(sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? new (p) T{} : nullptr;
}

template<class T>
static void boot_release(void *p) {
    static_cast<T *>(p)->~T();
    heap_caps_free(p);
}

// Execute a single allocation or release. The owner chooses which resources
// belong to this attempt and when they can be released.
static bool boot_resource(uint8_t op, CoffeeBootCommand &cmd) {
    auto *items = static_cast<uint8_t *>(cmd.resource);
    auto *shots = static_cast<ShotStorage *>(cmd.resource);
    switch (op) {
    case COFFEE_BOOT_FREE: heap_caps_free(items); return true;
    case COFFEE_BOOT_DELETE_QUEUE: vQueueDelete(static_cast<QueueHandle_t>(cmd.resource)); return true;
    case COFFEE_BOOT_DROP_TELEMETRY: boot_release<TelemetryState>(items); return true;
    case COFFEE_BOOT_DROP_BREW: boot_release<BrewPumpDecisionScratch>(items); return true;
    case COFFEE_BOOT_DROP_SHOTS:
        if (shots->json) heap_caps_free(shots->json);
        boot_release<ShotStorage>(shots);
        return true;
    }
    const auto before = internal_heap_sample();
    auto allocated = [&](const char *name, void *p) {
        cmd.resource = p;
        if (p) return true;
        record_data_plane_start_allocation_failure(name, before, internal_heap_sample());
        return false;
    };
    constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    switch (op) {
    case COFFEE_BOOT_CAPTURE_ITEMS:
        return allocated("telemetry PSRAM buffer",
            heap_caps_malloc(kCaptureQueueDepth * sizeof(TelemetryInput), caps));
    case COFFEE_BOOT_CAPTURES:
        return allocated("telemetry static queue", xQueueCreateStatic(
            kCaptureQueueDepth, sizeof(TelemetryInput), items, &telemetry_control));
    case COFFEE_BOOT_EVENT_ITEMS:
        return allocated("shot event PSRAM buffer",
            heap_caps_malloc(kShotEventQueueDepth * sizeof(coffee_shot_event_t), caps));
    case COFFEE_BOOT_EVENTS:
        return allocated("shot event static queue", xQueueCreateStatic(
            kShotEventQueueDepth, sizeof(coffee_shot_event_t), items, &event_control));
    case COFFEE_BOOT_JOB_ITEMS:
        return allocated("shot job queue",
            heap_caps_malloc(kShotJobQueueDepth * sizeof(coffee_shot_request_t), caps));
    case COFFEE_BOOT_JOBS:
        return allocated("shot job queue", xQueueCreateStatic(
            kShotJobQueueDepth, sizeof(coffee_shot_request_t), items, &job_control));
    case COFFEE_BOOT_LOGS:
        return allocated("storage log queue", xQueueCreate(kLogRequestQueueDepth, sizeof(coffee_log_request_t)));
    case COFFEE_BOOT_OTA:
        return allocated("OTA queue", xQueueCreate(kOtaQueueDepth, sizeof(OtaCommand)));
    case COFFEE_BOOT_SHOTS:
        coffee_startup_diagnostics_checkpoint(
            "startup_queues_ready", "main", "ok", nullptr);
        coffee_startup_diagnostics_checkpoint(
            "shot_query_buffers_enter", "main", "enter", nullptr);
        return allocated("shot query PSRAM buffers", boot_construct<ShotStorage>());
    case COFFEE_BOOT_JSON:
        shots->json = static_cast<char *>(heap_caps_malloc(kShotJobJsonBytes, caps));
        if (shots->json) coffee_startup_diagnostics_checkpoint(
            "shot_query_buffers_ready", "main", "ok", nullptr);
        return allocated("shot query PSRAM buffers", shots->json);
    case COFFEE_BOOT_BREW:
        return allocated("brew pump decision scratch PSRAM", boot_construct<BrewPumpDecisionScratch>());
    case COFFEE_BOOT_TELEMETRY:
        return allocated("telemetry state PSRAM", boot_construct<TelemetryState>());
    default: return false;
    }
}
