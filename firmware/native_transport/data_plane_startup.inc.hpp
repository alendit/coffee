// The Rust owner selects an allocation and retains its token. Only item
// arrays use PSRAM. FreeRTOS can access the control blocks with the flash
// cache disabled, so they live in internal RAM for the entire boot.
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

extern "C" void *coffee_start_reserve(uint8_t kind, void *input) {
    constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    auto *items = static_cast<uint8_t *>(input);
    switch (kind) {
    case COFFEE_BOOT_CAPTURE_ITEMS:
        return heap_caps_malloc(kCaptureQueueDepth * sizeof(TelemetryInput), caps);
    case COFFEE_BOOT_CAPTURES:
        return xQueueCreateStatic(kCaptureQueueDepth, sizeof(TelemetryInput),
                                  items, &telemetry_control);
    case COFFEE_BOOT_EVENT_ITEMS:
        return heap_caps_malloc(kShotEventQueueDepth * sizeof(coffee_shot_event_t), caps);
    case COFFEE_BOOT_EVENTS:
        return xQueueCreateStatic(kShotEventQueueDepth, sizeof(coffee_shot_event_t),
                                  items, &event_control);
    case COFFEE_BOOT_JOB_ITEMS:
        return heap_caps_malloc(kShotJobQueueDepth * sizeof(coffee_shot_request_t), caps);
    case COFFEE_BOOT_JOBS:
        return xQueueCreateStatic(kShotJobQueueDepth, sizeof(coffee_shot_request_t),
                                  items, &job_control);
    case COFFEE_BOOT_LOGS:
        return xQueueCreate(kLogRequestQueueDepth, sizeof(coffee_log_request_t));
    case COFFEE_BOOT_OTA:
        return xQueueCreate(kOtaQueueDepth, sizeof(OtaCommand));
    case COFFEE_BOOT_SHOTS:
        return boot_construct<ShotStorage>();
    case COFFEE_BOOT_JSON: {
        auto *shots = static_cast<ShotStorage *>(input);
        shots->json = static_cast<char *>(heap_caps_malloc(kShotJobJsonBytes, caps));
        return shots->json;
    }
    case COFFEE_BOOT_BREW:
        return boot_construct<BrewPumpDecisionScratch>();
    case COFFEE_BOOT_TELEMETRY:
        return boot_construct<TelemetryState>();
    default:
        return nullptr;
    }
}

extern "C" void coffee_start_release(uint8_t kind, void *token) {
    switch (kind) {
    case COFFEE_BOOT_CAPTURE_ITEMS:
    case COFFEE_BOOT_EVENT_ITEMS:
    case COFFEE_BOOT_JOB_ITEMS:
        heap_caps_free(token);
        break;
    case COFFEE_BOOT_CAPTURES:
    case COFFEE_BOOT_EVENTS:
    case COFFEE_BOOT_JOBS:
    case COFFEE_BOOT_LOGS:
    case COFFEE_BOOT_OTA:
        vQueueDelete(static_cast<QueueHandle_t>(token));
        break;
    case COFFEE_BOOT_SHOTS: {
        auto *shots = static_cast<ShotStorage *>(token);
        if (shots->json) heap_caps_free(shots->json);
        boot_release<ShotStorage>(shots);
        break;
    }
    case COFFEE_BOOT_BREW:
        boot_release<BrewPumpDecisionScratch>(token);
        break;
    case COFFEE_BOOT_TELEMETRY:
        boot_release<TelemetryState>(token);
        break;
    }
}
