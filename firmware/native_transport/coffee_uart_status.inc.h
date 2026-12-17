static const char *state_name(coffee_state_t state) {
    switch (state) {
        case COFFEE_STATE_STARTING: return "starting";
        case COFFEE_STATE_RUNNING: return "running";
        case COFFEE_STATE_STOPPING: return "stopping";
        case COFFEE_STATE_FAULT: return "fault";
        case COFFEE_STATE_STOPPED:
        default: return "stopped";
    }
}

static const char *error_name(coffee_error_t error) {
    switch (error) {
        case COFFEE_ERR_BUSY: return "busy_or_uart_owned";
        case COFFEE_ERR_INSTALL: return "uart_install_or_configure";
        case COFFEE_ERR_WORKER_CREATE: return "worker_create";
        case COFFEE_ERR_WORKER_STOP: return "worker_stop_timeout";
        case COFFEE_ERR_TX_DRAIN: return "tx_drain_timeout";
        case COFFEE_ERR_DRIVER_DELETE: return "uart_driver_delete";
        case COFFEE_ERR_TX_IO: return "uart_io";
        case COFFEE_ERR_TX_STALLED: return "tx_fifo_stalled";
        case COFFEE_ERR_CANCELLED: return "cancelled";
        case COFFEE_ERR_INVALID_WRITE: return "invalid_tx_write";
        case COFFEE_ERR_CONTROL_OWNS_TARGET: return "control_owns_target";
        case COFFEE_OK:
        default: return "none";
    }
}

static void dict_store(mp_obj_t dict, qstr key, mp_obj_t value) {
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), value);
}

static void dict_store_dynamic_key(mp_obj_t dict, const char *key, mp_obj_t value);

static mp_obj_t coffee_uart_rx_to_tx_histogram_dict(
    const coffee_rx_to_tx_histogram_t *histogram) {
    mp_obj_t bucket_upper_us[COFFEE_RX_TO_TX_BUCKET_COUNT] = {
        MP_OBJ_NEW_SMALL_INT(100), MP_OBJ_NEW_SMALL_INT(250),
        MP_OBJ_NEW_SMALL_INT(500), MP_OBJ_NEW_SMALL_INT(1000),
        MP_OBJ_NEW_SMALL_INT(2500), mp_const_none,
    };
    mp_obj_t bucket_counts[COFFEE_RX_TO_TX_BUCKET_COUNT];
    uint64_t samples = 0;
    for (size_t i = 0; i < COFFEE_RX_TO_TX_BUCKET_COUNT; ++i) {
        bucket_counts[i] = mp_obj_new_int_from_uint(histogram->buckets[i]);
        samples += histogram->buckets[i];
    }

    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_scope,
        mp_obj_new_str("uart_read_to_tx_fifo_enqueue_us", 31));
    dict_store(result, MP_QSTR_samples, mp_obj_new_int_from_ull(samples));
    dict_store(result, MP_QSTR_incomplete,
        mp_obj_new_int_from_uint(histogram->incomplete));
    dict_store(result, MP_QSTR_max_us,
        mp_obj_new_int_from_uint(histogram->max_us));
    dict_store(result, MP_QSTR_saturated,
        histogram->saturated ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_bucket_upper_us,
        mp_obj_new_tuple(COFFEE_RX_TO_TX_BUCKET_COUNT, bucket_upper_us));
    dict_store(result, MP_QSTR_bucket_counts,
        mp_obj_new_tuple(COFFEE_RX_TO_TX_BUCKET_COUNT, bucket_counts));
    return result;
}

static mp_obj_t coffee_uart_status_dict(void) {
    coffee_lifecycle_t lifecycle = lifecycle_snapshot();
    coffee_state_t state = lifecycle.state;
    mp_obj_t result = mp_obj_new_dict(0);
    uint32_t capture_dropped = 0;
    uint32_t capture_queued = 0;
    uint32_t rx_lcc = 0, rx_gicar = 0;
    uint32_t tx_lcc = 0, tx_gicar = 0;
    uint32_t generated_commands = 0;
    uint32_t generated_req_lcc = 0, generated_req_gicar = 0;
    uint32_t generated_enq_lcc = 0, generated_enq_gicar = 0;
    uint32_t generated_pending_lcc = 0, generated_pending_gicar = 0;
    uint32_t generated_pending_total = 0;
    uint32_t target_lock_timeouts = 0;
    uint32_t rx_discard_lcc = 0, rx_discard_gicar = 0;
    uint32_t abandoned, read_errors, overruns, framing, parity, worker_errors;
    uint32_t worker_stack_min_free_bytes = UINT32_MAX;
    coffee_rx_to_tx_histogram_t rx_to_tx_fifo[COFFEE_TRANSPORT_PORTS] = {};
    coffee_error_t last_error;
    bool drained, completion_unknown, command_available;
    char runtime_id[65];

#if ( configUSE_TRACE_FACILITY == 1 ) && \
    ( configGENERATE_RUN_TIME_STATS == 1 )
    dict_store(result, MP_QSTR_runtime_profile_available, mp_const_true);
#else
    dict_store(result, MP_QSTR_runtime_profile_available, mp_const_false);
#endif

    capture_lock();
    coffee_capture_ring_t *storage_records = coffee_uart.storage_records;
    capture_dropped = storage_records == NULL ? 0 : storage_records->dropped;
    capture_queued = storage_records == NULL ? 0 : storage_records->count;
    capture_unlock();
    state_lock();
    rx_lcc = coffee_uart.rx_bytes[COFFEE_DIR_LCC_TO_GICAR];
    rx_gicar = coffee_uart.rx_bytes[COFFEE_DIR_GICAR_TO_LCC];
    tx_gicar = coffee_uart.tx_fifo_bytes[COFFEE_DIR_LCC_TO_GICAR];
    tx_lcc = coffee_uart.tx_fifo_bytes[COFFEE_DIR_GICAR_TO_LCC];
    generated_commands = coffee_uart.generated_command_count;
    generated_req_lcc = coffee_uart.generated_bytes_requested[
        COFFEE_DIR_LCC_TO_GICAR];
    generated_req_gicar = coffee_uart.generated_bytes_requested[
        COFFEE_DIR_GICAR_TO_LCC];
    generated_enq_lcc = coffee_uart.generated_bytes_enqueued[
        COFFEE_DIR_LCC_TO_GICAR];
    generated_enq_gicar = coffee_uart.generated_bytes_enqueued[
        COFFEE_DIR_GICAR_TO_LCC];
    generated_pending_lcc = coffee_uart.generated_admission.pending_by_direction[
        COFFEE_DIR_LCC_TO_GICAR];
    generated_pending_gicar = coffee_uart.generated_admission.pending_by_direction[
        COFFEE_DIR_GICAR_TO_LCC];
    generated_pending_total = coffee_uart.generated_admission.pending_total;
    target_lock_timeouts = coffee_uart.target_write_lock_timeouts;
    rx_discard_lcc = coffee_uart.rx_buffer_discarded[0];
    rx_discard_gicar = coffee_uart.rx_buffer_discarded[1];
    abandoned = coffee_uart.abandoned_bytes;
    read_errors = coffee_uart.read_errors;
    overruns = coffee_uart.rx_overruns;
    framing = coffee_uart.framing_errors;
    parity = coffee_uart.parity_errors;
    worker_errors = coffee_uart.worker_errors;
    for (size_t i = 0; i < COFFEE_TRANSPORT_PORTS; ++i) {
        rx_to_tx_fifo[i] = coffee_uart.rx_to_tx_fifo[i];
        if (coffee_uart.worker_stack_min_free_bytes[i] <
            worker_stack_min_free_bytes) {
            worker_stack_min_free_bytes =
                coffee_uart.worker_stack_min_free_bytes[i];
        }
    }
    coffee_client_snapshot(&coffee_uart.client, runtime_id);
    command_available = coffee_client_running(&coffee_uart.client,
        coffee_uart.published_lifecycle.state, coffee_uart.start_committed,
        coffee_uart.stop_requested, coffee_uart.async_fault);
    state_unlock();
    last_error = lifecycle.last_error;
    drained = lifecycle.tx_drain_complete;
    completion_unknown = lifecycle.tx_wire_completion_unknown;
    if (worker_stack_min_free_bytes == UINT32_MAX) {
        worker_stack_min_free_bytes = 0;
    }

    dict_store(result, MP_QSTR_state,
               mp_obj_new_str(state_name(state), strlen(state_name(state))));
    dict_store(result, MP_QSTR_stopped,
               state == COFFEE_STATE_STOPPED ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_generated_command_available,
               command_available ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_runtime_id,
               mp_obj_new_str(runtime_id,
                              strlen(runtime_id)));
    dict_store(result, MP_QSTR_profile_revision,
               mp_obj_new_str(coffee_uart.profile_revision,
                              strlen(coffee_uart.profile_revision)));
    dict_store(result, MP_QSTR_transport_revision,
               mp_obj_new_str(COFFEE_TRANSPORT_REVISION,
                              sizeof(COFFEE_TRANSPORT_REVISION) - 1));
    dict_store(result, MP_QSTR_firmware_revision,
               mp_obj_new_str(COFFEE_FIRMWARE_REVISION,
                              sizeof(COFFEE_FIRMWARE_REVISION) - 1));
    dict_store(result, MP_QSTR_decoder_revision,
               mp_obj_new_str("none", 4));
    dict_store(result, MP_QSTR_capture_schema_revision,
               mp_obj_new_int(COFFEE_CAPTURE_SCHEMA_REVISION));
    dict_store(result, MP_QSTR_capture_queued,
               mp_obj_new_int_from_uint(capture_queued));
    dict_store(result, MP_QSTR_capture_dropped,
               mp_obj_new_int_from_uint(capture_dropped));
    dict_store(result, MP_QSTR_rx_bytes_lcc_to_gicar,
               mp_obj_new_int_from_uint(rx_lcc));
    dict_store(result, MP_QSTR_rx_bytes_gicar_to_lcc,
               mp_obj_new_int_from_uint(rx_gicar));
    mp_obj_t rx_to_tx = mp_obj_new_dict(0);
    dict_store(rx_to_tx, MP_QSTR_lcc_to_gicar,
        coffee_uart_rx_to_tx_histogram_dict(
            &rx_to_tx_fifo[COFFEE_DIR_LCC_TO_GICAR]));
    dict_store(rx_to_tx, MP_QSTR_gicar_to_lcc,
        coffee_uart_rx_to_tx_histogram_dict(
            &rx_to_tx_fifo[COFFEE_DIR_GICAR_TO_LCC]));
    dict_store(result, MP_QSTR_rx_to_tx_fifo_histogram, rx_to_tx);
    dict_store(result, MP_QSTR_tx_fifo_bytes_lcc_to_gicar,
               mp_obj_new_int_from_uint(tx_gicar));
    dict_store(result, MP_QSTR_tx_fifo_bytes_gicar_to_lcc,
               mp_obj_new_int_from_uint(tx_lcc));
    dict_store(result, MP_QSTR_generated_command_count,
               mp_obj_new_int_from_uint(generated_commands));
    dict_store(result, MP_QSTR_generated_queue_pending_total,
                     mp_obj_new_int_from_uint(generated_pending_total));
    dict_store(result, MP_QSTR_generated_queue_pending_lcc_to_gicar,
                     mp_obj_new_int_from_uint(generated_pending_lcc));
    dict_store(result, MP_QSTR_generated_queue_pending_gicar_to_lcc,
                     mp_obj_new_int_from_uint(generated_pending_gicar));
    dict_store(result, MP_QSTR_generated_bytes_requested_lcc_to_gicar,
               mp_obj_new_int_from_uint(generated_req_lcc));
    dict_store(result, MP_QSTR_generated_bytes_requested_gicar_to_lcc,
               mp_obj_new_int_from_uint(generated_req_gicar));
    dict_store(result, MP_QSTR_generated_bytes_enqueued_lcc_to_gicar,
               mp_obj_new_int_from_uint(generated_enq_lcc));
    dict_store(result, MP_QSTR_generated_bytes_enqueued_gicar_to_lcc,
               mp_obj_new_int_from_uint(generated_enq_gicar));
    dict_store(result, MP_QSTR_target_write_lock_timeouts,
               mp_obj_new_int_from_uint(target_lock_timeouts));
    dict_store(result, MP_QSTR_rx_buffer_discarded_lcc_bytes,
               mp_obj_new_int_from_uint(rx_discard_lcc));
    dict_store(result, MP_QSTR_rx_buffer_discarded_gicar_bytes,
               mp_obj_new_int_from_uint(rx_discard_gicar));
    dict_store(result, MP_QSTR_abandoned_unsent_bytes,
               mp_obj_new_int_from_uint(abandoned));
    dict_store(result, MP_QSTR_read_errors,
               mp_obj_new_int_from_uint(read_errors));
    dict_store(result, MP_QSTR_rx_overruns,
               mp_obj_new_int_from_uint(overruns));
    dict_store(result, MP_QSTR_framing_errors,
               mp_obj_new_int_from_uint(framing));
    dict_store(result, MP_QSTR_parity_errors,
               mp_obj_new_int_from_uint(parity));
    dict_store(result, MP_QSTR_worker_errors,
               mp_obj_new_int_from_uint(worker_errors));
    dict_store(result, MP_QSTR_worker_stack_min_free_bytes,
               mp_obj_new_int_from_uint(worker_stack_min_free_bytes));
    dict_store(result, MP_QSTR_tx_drain_complete,
               drained ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_tx_wire_completion_unknown,
               completion_unknown ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_last_error,
               mp_obj_new_str(error_name(last_error), strlen(error_name(last_error))));
    return result;
}

static mp_obj_t coffee_uart_status(void) {
    return coffee_uart_status_dict();
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_status_obj, coffee_uart_status);

static mp_obj_t coffee_uart_live_status(void) {
    coffee_lifecycle_t lifecycle = lifecycle_snapshot();
    state_lock();
    bool command_available = coffee_client_running(&coffee_uart.client,
        coffee_uart.published_lifecycle.state, coffee_uart.start_committed,
        coffee_uart.stop_requested, coffee_uart.async_fault);
    state_unlock();
    mp_obj_t result = mp_obj_new_dict(0);
    const char *state = state_name(lifecycle.state);
    dict_store(result, MP_QSTR_state,
        mp_obj_new_str(state, strlen(state)));
    dict_store(result, MP_QSTR_generated_command_available,
        command_available ? mp_const_true : mp_const_false);
    return result;
}
