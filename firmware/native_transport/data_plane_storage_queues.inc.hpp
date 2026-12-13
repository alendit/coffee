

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

void delete_resource_history_queues();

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
        delete_resource_history_queues();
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
