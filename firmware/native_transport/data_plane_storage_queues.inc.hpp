

struct InternalHeapSample {
    uint32_t free_bytes;
    uint32_t largest_block;
};

InternalHeapSample internal_heap_sample() {
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    return {
        static_cast<uint32_t>(heap_caps_get_free_size(caps)),
        static_cast<uint32_t>(heap_caps_get_largest_free_block(caps)),
    };
}

QueueHandle_t create_telemetry_queue(const char **failure_stage) {
    if (failure_stage != nullptr) {
        *failure_stage = "telemetry PSRAM buffer";
    }
    if (s_telemetry_queue_storage != nullptr) {
        if (failure_stage != nullptr) {
            *failure_stage = "telemetry queue active";
        }
        return nullptr;
    }

    const size_t storage_bytes = kCaptureQueueDepth * sizeof(TelemetryInput);
    uint8_t *storage = static_cast<uint8_t *>(heap_caps_malloc(
        storage_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (storage == nullptr) return nullptr;

    if (failure_stage != nullptr) {
        *failure_stage = "telemetry static queue";
    }
    QueueHandle_t queue = xQueueCreateStatic(
        kCaptureQueueDepth, sizeof(TelemetryInput), storage,
        &s_telemetry_queue_control);
    if (queue == nullptr) {
        heap_caps_free(storage);
        s_telemetry_queue_control = {};
        return nullptr;
    }

    s_telemetry_queue_storage = storage;
    if (failure_stage != nullptr) *failure_stage = nullptr;
    return queue;
}

void delete_telemetry_queue(QueueHandle_t queue) {
    if (queue != nullptr) vQueueDelete(queue);
    uint8_t *storage = s_telemetry_queue_storage;
    s_telemetry_queue_storage = nullptr;
    s_telemetry_queue_control = {};
    if (storage != nullptr) heap_caps_free(storage);
}

QueueHandle_t create_shot_event_queue(const char **failure_stage) {
    if (failure_stage != nullptr) *failure_stage = "shot event PSRAM buffer";
    if (s_shot_event_queue_storage != nullptr) {
        if (failure_stage != nullptr) *failure_stage = "shot event queue active";
        return nullptr;
    }
    const size_t storage_bytes =
        kShotEventQueueDepth * sizeof(coffee_shot_event_t);
    uint8_t *storage = static_cast<uint8_t *>(heap_caps_malloc(
        storage_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (storage == nullptr) return nullptr;
    if (failure_stage != nullptr) *failure_stage = "shot event static queue";
    QueueHandle_t queue = xQueueCreateStatic(kShotEventQueueDepth,
        sizeof(coffee_shot_event_t), storage, &s_shot_event_queue_control);
    if (queue == nullptr) {
        heap_caps_free(storage);
        s_shot_event_queue_control = {};
        return nullptr;
    }
    s_shot_event_queue_storage = storage;
    if (failure_stage != nullptr) *failure_stage = nullptr;
    return queue;
}

void delete_shot_event_queue(QueueHandle_t queue) {
    if (queue != nullptr) vQueueDelete(queue);
    uint8_t *storage = s_shot_event_queue_storage;
    s_shot_event_queue_storage = nullptr;
    s_shot_event_queue_control = {};
    if (storage != nullptr) heap_caps_free(storage);
}

bool create_resource_history_queues() {
    if (s_resource_free_queue != nullptr && s_resource_ready_queue != nullptr &&
        s_resource_buffers[0] != nullptr && s_resource_buffers[1] != nullptr) {
        return true;
    }
    s_resource_free_queue = xQueueCreate(2, sizeof(ResourceHistoryBuffer *));
    s_resource_ready_queue = xQueueCreate(2, sizeof(ResourceHistoryBuffer *));
    for (size_t i = 0; i < 2; ++i) {
        s_resource_buffers[i] = static_cast<ResourceHistoryBuffer *>(
            heap_caps_calloc(1, sizeof(ResourceHistoryBuffer),
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    bool okay = s_resource_free_queue != nullptr &&
        s_resource_ready_queue != nullptr && s_resource_buffers[0] != nullptr &&
        s_resource_buffers[1] != nullptr;
    for (size_t i = 0; okay && i < 2; ++i) {
        ResourceHistoryBuffer *buffer = s_resource_buffers[i];
        okay = xQueueSend(s_resource_free_queue, &buffer, 0) == pdTRUE;
    }
    if (!okay) {
        if (s_resource_free_queue != nullptr) {
            vQueueDelete(s_resource_free_queue);
            s_resource_free_queue = nullptr;
        }
        if (s_resource_ready_queue != nullptr) {
            vQueueDelete(s_resource_ready_queue);
            s_resource_ready_queue = nullptr;
        }
        for (size_t i = 0; i < 2; ++i) {
            if (s_resource_buffers[i] != nullptr) {
                heap_caps_free(s_resource_buffers[i]);
                s_resource_buffers[i] = nullptr;
            }
        }
        portENTER_CRITICAL(&s_lock);
        s_status.resource_history_state = 2;
        coffee_text_copy(s_status.resource_history_error,
            sizeof(s_status.resource_history_error), "resource queue allocation failed");
        ++s_status.resource_history_errors;
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    s_status.resource_history_state = 1;
    s_status.resource_history_error[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    return true;
}

void delete_resource_history_queues() {
    if (s_resource_free_queue != nullptr) {
        vQueueDelete(s_resource_free_queue);
        s_resource_free_queue = nullptr;
    }
    if (s_resource_ready_queue != nullptr) {
        vQueueDelete(s_resource_ready_queue);
        s_resource_ready_queue = nullptr;
    }
    for (size_t i = 0; i < 2; ++i) {
        if (s_resource_buffers[i] != nullptr) {
            heap_caps_free(s_resource_buffers[i]);
            s_resource_buffers[i] = nullptr;
        }
    }
}

void resource_history_drop(const char *reason, bool write_error) {
    char copied_reason[64] = {};
    if (reason != nullptr)
        coffee_text_copy(copied_reason, sizeof(copied_reason), reason);
    portENTER_CRITICAL(&s_lock);
    ++s_status.resource_history_dropped;
    if (write_error) ++s_status.resource_history_errors;
    if (reason != nullptr) {
        memcpy(s_status.resource_history_error, copied_reason,
               sizeof(s_status.resource_history_error));
    }
    portEXIT_CRITICAL(&s_lock);
}

ResourceHistoryBuffer *resource_history_pop() {
    ResourceHistoryBuffer *buffer = nullptr;
    if (s_resource_ready_queue == nullptr ||
        xQueueReceive(s_resource_ready_queue, &buffer, 0) != pdTRUE) {
        return nullptr;
    }
    return buffer;
}

void resource_history_release(ResourceHistoryBuffer *buffer) {
    if (buffer == nullptr || s_resource_free_queue == nullptr ||
        xQueueSend(s_resource_free_queue, &buffer, 0) != pdTRUE) {
        resource_history_drop("resource buffer return failed", true);
    }
}

QueueHandle_t create_shot_job_queue() {
    if (s_shot_job_queue_storage != nullptr) return nullptr;
    const size_t bytes = kShotJobQueueDepth * sizeof(coffee_shot_request_t);
    uint8_t *storage = static_cast<uint8_t *>(heap_caps_malloc(
        bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (storage == nullptr) return nullptr;
    // Requests are copied by ordinary tasks before file/flash processing.
    // Keep FreeRTOS control data internal, as for the recording-event queue.
    QueueHandle_t queue = xQueueCreateStatic(kShotJobQueueDepth,
        sizeof(coffee_shot_request_t), storage, &s_shot_job_queue_control);
    if (queue == nullptr) {
        heap_caps_free(storage);
        s_shot_job_queue_control = {};
        return nullptr;
    }
    s_shot_job_queue_storage = storage;
    return queue;
}

void delete_shot_job_queue(QueueHandle_t queue) {
    if (queue != nullptr) vQueueDelete(queue);
    uint8_t *storage = s_shot_job_queue_storage;
    s_shot_job_queue_storage = nullptr;
    s_shot_job_queue_control = {};
    if (storage != nullptr) heap_caps_free(storage);
}