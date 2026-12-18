

void record_data_plane_start_allocation_failure(
    const char *stage, const InternalHeapSample &before,
    const InternalHeapSample &after) {
    portENTER_CRITICAL(&s_lock);
    {
        coffee_text_t output_text = coffee_text_begin(s_data_plane_start_error, sizeof(s_data_plane_start_error));
        coffee_text_append(&output_text, "native data-plane allocation failed at ");
        coffee_text_append(&output_text, stage);
        coffee_text_append(&output_text, "; internal free ");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(before.free_bytes), 10, 0, 0);
        coffee_text_append(&output_text, "->");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(after.free_bytes), 10, 0, 0);
        coffee_text_append(&output_text, ", largest ");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(before.largest_block), 10, 0, 0);
        coffee_text_append(&output_text, "->");
        coffee_text_unsigned(&output_text, static_cast<unsigned long>(after.largest_block), 10, 0, 0);
    }
    portEXIT_CRITICAL(&s_lock);
    coffee_startup_diagnostics_fail("data_plane_start_allocation_failed",
        "main", s_data_plane_start_error);
}

void status_error(const char *message) {
    portENTER_CRITICAL(&s_lock);
    if (s_storage_errors != UINT32_MAX) {
        ++s_storage_errors;
    }
    s_storage_state = 2;
    coffee_text_copy(s_storage_error, sizeof(s_storage_error), message);
    portEXIT_CRITICAL(&s_lock);
}

struct StorageFailureContext {
    uint64_t occurred_monotonic_us;
    uint64_t sd_total_bytes;
    uint64_t sd_free_bytes;
    uint32_t capture_queue_depth;
    uint32_t capture_queue_high_water;
    uint32_t capture_queue_dropped;
    uint32_t shot_queue_depth;
    uint32_t shot_queue_high_water;
    uint32_t shot_queue_dropped;
    uint8_t sd_info_valid;
};

// Retained separately so common status reads keep their original footprint.
static_assert(sizeof(coffee_capture_storage_failure_t) +
                  sizeof(coffee_shot_store_storage_failure_t) <= 256,
              "first storage failure diagnostics must stay within 256 bytes");
static_assert(sizeof(StorageFailureContext) <= 56,
              "failure-only storage context must remain compact");

__attribute__((noinline))
void snapshot_storage_failure_context(StorageFailureContext *context) {
    if (context == nullptr) return;
    memset(context, 0, sizeof(*context));
    context->occurred_monotonic_us = now_us();
    coffee_uart_storage_queue_snapshot(&context->capture_queue_depth,
        &context->capture_queue_high_water,
        &context->capture_queue_dropped);
    context->shot_queue_depth = s_shot_event_queue == nullptr ? 0 :
        uxQueueMessagesWaiting(s_shot_event_queue);
    portENTER_CRITICAL(&s_lock);
    context->shot_queue_high_water = s_status.shot_queue_high_water;
    context->shot_queue_dropped = s_status.shot_queue_dropped;
    portEXIT_CRITICAL(&s_lock);
    if (s_sd_card != nullptr && esp_vfs_fat_info("/sd",
            &context->sd_total_bytes, &context->sd_free_bytes) == ESP_OK) {
        context->sd_info_valid = 1;
    }
}

bool capture_failure_already_saved() {
    portENTER_CRITICAL(&s_lock);
    const bool saved = s_first_capture_failure.valid != 0;
    portEXIT_CRITICAL(&s_lock);
    return saved;
}

__attribute__((noinline))
void record_first_capture_failure(int error_number, bool stream_error,
                                  size_t bytes_written,
                                  size_t bytes_requested,
                                  uint64_t failed_latency_us) {
    if (capture_failure_already_saved()) return;
    StorageFailureContext context = {};
    snapshot_storage_failure_context(&context);
    coffee_capture_storage_failure_t failure = {};
    failure.occurred_monotonic_us = context.occurred_monotonic_us;
    failure.sd_total_bytes = context.sd_total_bytes;
    failure.sd_free_bytes = context.sd_free_bytes;
    failure.capture_queue_depth = context.capture_queue_depth;
    failure.capture_queue_high_water = context.capture_queue_high_water;
    failure.capture_queue_dropped = context.capture_queue_dropped;
    failure.shot_queue_depth = context.shot_queue_depth;
    failure.shot_queue_high_water = context.shot_queue_high_water;
    failure.shot_queue_dropped = context.shot_queue_dropped;
    failure.error_number = static_cast<uint32_t>(error_number);
    failure.bytes_written = static_cast<uint32_t>(bytes_written);
    failure.bytes_requested = static_cast<uint32_t>(bytes_requested);
    failure.failed_latency_us = failed_latency_us > UINT32_MAX ? UINT32_MAX :
        static_cast<uint32_t>(failed_latency_us);
    failure.stream_error = stream_error ? 1U : 0U;
    failure.sd_info_valid = context.sd_info_valid;
    failure.valid = 1;
    portENTER_CRITICAL(&s_lock);
    if (s_first_capture_failure.valid == 0) {
        memcpy(failure.path, s_status.active_path, sizeof(failure.path));
        s_first_capture_failure = failure;
    }
    portEXIT_CRITICAL(&s_lock);
}

bool shot_store_failure_already_saved() {
    portENTER_CRITICAL(&s_lock);
    const bool saved = s_first_shot_store_failure.valid != 0;
    portEXIT_CRITICAL(&s_lock);
    return saved;
}

__attribute__((noinline))
void record_first_shot_store_failure(int result_code,
                                     int extended_result_code) {
    if (shot_store_failure_already_saved()) return;
    StorageFailureContext context = {};
    snapshot_storage_failure_context(&context);
    coffee_shot_store_storage_failure_t failure = {};
    failure.occurred_monotonic_us = context.occurred_monotonic_us;
    failure.sd_total_bytes = context.sd_total_bytes;
    failure.sd_free_bytes = context.sd_free_bytes;
    failure.capture_queue_depth = context.capture_queue_depth;
    failure.capture_queue_high_water = context.capture_queue_high_water;
    failure.capture_queue_dropped = context.capture_queue_dropped;
    failure.shot_queue_depth = context.shot_queue_depth;
    failure.shot_queue_high_water = context.shot_queue_high_water;
    failure.shot_queue_dropped = context.shot_queue_dropped;
    failure.result_code = static_cast<uint32_t>(result_code);
    failure.extended_result_code =
        static_cast<uint32_t>(extended_result_code);
    const int primary_result = result_code & 0xff;
    if (primary_result == SQLITE_IOERR || primary_result == SQLITE_CANTOPEN) {
        failure.vfs_error_valid = coffee_sqlite_vfs_copy_last_error(
            failure.vfs_error, sizeof(failure.vfs_error)) > 0 ? 1U : 0U;
    }
    failure.sd_info_valid = context.sd_info_valid;
    failure.valid = 1;
    portENTER_CRITICAL(&s_lock);
    if (s_first_shot_store_failure.valid == 0)
        s_first_shot_store_failure = failure;
    portEXIT_CRITICAL(&s_lock);
}

void storage_stage_error(const char *stage, esp_err_t operation,
                         int filesystem_errno, esp_err_t card_status) {
    char message[sizeof(s_storage_error)];
    {
        coffee_text_t output_text = coffee_text_begin(message, sizeof(message));
        coffee_text_append(&output_text, stage);
        coffee_text_append(&output_text, " op=");
        coffee_text_append(&output_text, esp_err_to_name(operation));
        coffee_text_append(&output_text, " errno=");
        coffee_text_signed(&output_text, filesystem_errno);
        coffee_text_append(&output_text, " card=");
        coffee_text_append(&output_text, esp_err_to_name(card_status));
    }
    status_error(message);
}