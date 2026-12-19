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
    mp_obj_t bucket_upper_us[COFFEE_UART_BUCKET_COUNT] = {
        MP_OBJ_NEW_SMALL_INT(100), MP_OBJ_NEW_SMALL_INT(250),
        MP_OBJ_NEW_SMALL_INT(500), MP_OBJ_NEW_SMALL_INT(1000),
        MP_OBJ_NEW_SMALL_INT(2500), mp_const_none,
    };
    mp_obj_t bucket_counts[COFFEE_UART_BUCKET_COUNT];
    uint64_t samples = 0;
    for (size_t i = 0; i < COFFEE_UART_BUCKET_COUNT; ++i) {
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
        mp_obj_new_tuple(COFFEE_UART_BUCKET_COUNT, bucket_upper_us));
    dict_store(result, MP_QSTR_bucket_counts,
        mp_obj_new_tuple(COFFEE_UART_BUCKET_COUNT, bucket_counts));
    return result;
}

static mp_obj_t coffee_uart_status_dict(void) {
    coffee_lifecycle_t lifecycle = lifecycle_snapshot();
    coffee_state_t state = lifecycle.state;
    mp_obj_t result = mp_obj_new_dict(0);
    uint32_t capture_dropped = 0;
    uint32_t capture_queued = 0;
    coffee_uart_traffic_t traffic;
    uint32_t generated_pending_lcc = 0, generated_pending_gicar = 0;
    uint32_t generated_pending_total = 0;
    coffee_error_t last_error;
    bool drained, completion_unknown, command_available;
    char runtime_id[65];

#if ( configUSE_TRACE_FACILITY == 1 ) && \
    ( configGENERATE_RUN_TIME_STATS == 1 )
    dict_store(result, MP_QSTR_runtime_profile_available, mp_const_true);
#else
    dict_store(result, MP_QSTR_runtime_profile_available, mp_const_false);
#endif

    coffee_uart_storage_queue_snapshot(&capture_queued, NULL, &capture_dropped);
    state_lock();
    coffee_uart_traffic_snapshot_locked(&traffic);
    generated_pending_lcc = coffee_command_pending(COFFEE_DIR_LCC_TO_GICAR);
    generated_pending_gicar = coffee_command_pending(COFFEE_DIR_GICAR_TO_LCC);
    generated_pending_total = generated_pending_lcc + generated_pending_gicar;
    coffee_client_snapshot(runtime_id);
    command_available = coffee_client_running(
        coffee_uart.published_lifecycle.state, coffee_uart.start_committed,
        coffee_uart.stop_requested, coffee_uart.async_fault);
    state_unlock();
    last_error = lifecycle.last_error;
    drained = lifecycle.tx_drain_complete;
    completion_unknown = lifecycle.tx_wire_completion_unknown;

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
               mp_obj_new_int_from_uint(traffic.rx_bytes[COFFEE_DIR_LCC_TO_GICAR]));
    dict_store(result, MP_QSTR_rx_bytes_gicar_to_lcc,
               mp_obj_new_int_from_uint(traffic.rx_bytes[COFFEE_DIR_GICAR_TO_LCC]));
    mp_obj_t rx_to_tx = mp_obj_new_dict(0);
    dict_store(rx_to_tx, MP_QSTR_lcc_to_gicar,
        coffee_uart_rx_to_tx_histogram_dict(
            &traffic.rx_to_tx_fifo[COFFEE_DIR_LCC_TO_GICAR]));
    dict_store(rx_to_tx, MP_QSTR_gicar_to_lcc,
        coffee_uart_rx_to_tx_histogram_dict(
            &traffic.rx_to_tx_fifo[COFFEE_DIR_GICAR_TO_LCC]));
    dict_store(result, MP_QSTR_rx_to_tx_fifo_histogram, rx_to_tx);
    dict_store(result, MP_QSTR_tx_fifo_bytes_lcc_to_gicar,
               mp_obj_new_int_from_uint(traffic.tx_fifo_bytes[COFFEE_DIR_LCC_TO_GICAR]));
    dict_store(result, MP_QSTR_tx_fifo_bytes_gicar_to_lcc,
               mp_obj_new_int_from_uint(traffic.tx_fifo_bytes[COFFEE_DIR_GICAR_TO_LCC]));
    dict_store(result, MP_QSTR_generated_command_count,
               mp_obj_new_int_from_uint(traffic.generated_command_count));
    dict_store(result, MP_QSTR_generated_queue_pending_total,
                     mp_obj_new_int_from_uint(generated_pending_total));
    dict_store(result, MP_QSTR_generated_queue_pending_lcc_to_gicar,
                     mp_obj_new_int_from_uint(generated_pending_lcc));
    dict_store(result, MP_QSTR_generated_queue_pending_gicar_to_lcc,
                     mp_obj_new_int_from_uint(generated_pending_gicar));
    dict_store(result, MP_QSTR_generated_bytes_requested_lcc_to_gicar,
               mp_obj_new_int_from_uint(traffic.generated_bytes_requested[0]));
    dict_store(result, MP_QSTR_generated_bytes_requested_gicar_to_lcc,
               mp_obj_new_int_from_uint(traffic.generated_bytes_requested[1]));
    dict_store(result, MP_QSTR_generated_bytes_enqueued_lcc_to_gicar,
               mp_obj_new_int_from_uint(traffic.generated_bytes_enqueued[0]));
    dict_store(result, MP_QSTR_generated_bytes_enqueued_gicar_to_lcc,
               mp_obj_new_int_from_uint(traffic.generated_bytes_enqueued[1]));
    dict_store(result, MP_QSTR_target_write_lock_timeouts,
               mp_obj_new_int_from_uint(traffic.target_write_lock_timeouts));
    dict_store(result, MP_QSTR_rx_buffer_discarded_lcc_bytes,
               mp_obj_new_int_from_uint(traffic.rx_buffer_discarded[0]));
    dict_store(result, MP_QSTR_rx_buffer_discarded_gicar_bytes,
               mp_obj_new_int_from_uint(traffic.rx_buffer_discarded[1]));
    dict_store(result, MP_QSTR_abandoned_unsent_bytes,
               mp_obj_new_int_from_uint(traffic.abandoned_bytes));
    dict_store(result, MP_QSTR_read_errors,
               mp_obj_new_int_from_uint(traffic.read_errors));
    dict_store(result, MP_QSTR_rx_overruns,
               mp_obj_new_int_from_uint(traffic.rx_overruns));
    dict_store(result, MP_QSTR_framing_errors,
               mp_obj_new_int_from_uint(traffic.framing_errors));
    dict_store(result, MP_QSTR_parity_errors,
               mp_obj_new_int_from_uint(traffic.parity_errors));
    dict_store(result, MP_QSTR_worker_errors,
               mp_obj_new_int_from_uint(traffic.worker_errors));
    dict_store(result, MP_QSTR_worker_stack_min_free_bytes,
               mp_obj_new_int_from_uint(traffic.worker_stack_min_free_bytes));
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
    bool command_available = coffee_client_running(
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
