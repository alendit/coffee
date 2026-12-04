static const char *diagnostic_probe_kind_name(
        coffee_scale_diag_probe_kind_t kind) {
    switch (kind) {
        case COFFEE_SCALE_DIAG_PROBE_MTU: return "mtu";
        case COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS:
            return "command_notifications";
        default: return "none";
    }
}

static const char *diagnostic_probe_state_name(
        coffee_scale_diag_probe_state_t state) {
    switch (state) {
        case COFFEE_SCALE_DIAG_STATE_IDLE: return "idle";
        case COFFEE_SCALE_DIAG_STATE_QUEUED: return "queued";
        case COFFEE_SCALE_DIAG_STATE_PENDING: return "pending";
        case COFFEE_SCALE_DIAG_STATE_COMPLETE: return "complete";
        case COFFEE_SCALE_DIAG_STATE_FAILED: return "failed";
        case COFFEE_SCALE_DIAG_STATE_UNKNOWN: return "unknown";
    }
    return "unknown";
}

static const char *att_rx_bucket_name(uint8_t bucket) {
    switch (bucket) {
        case COFFEE_SCALE_ATT_BUCKET_NOTIFY: return "notify";
        case COFFEE_SCALE_ATT_BUCKET_INDICATE: return "indicate";
        case COFFEE_SCALE_ATT_BUCKET_MULTI_NOTIFY: return "multi_notify";
        case COFFEE_SCALE_ATT_BUCKET_GATT_RESPONSE: return "gatt_response";
        default: return "other";
    }
}

static mp_obj_t link_diag_params_object(
        const coffee_scale_link_diag_params_t *params) {
    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_interval_min_1_25ms,
        mp_obj_new_int(params->interval_min));
    put(result, MP_QSTR_interval_max_1_25ms,
        mp_obj_new_int(params->interval_max));
    put(result, MP_QSTR_latency_events, mp_obj_new_int(params->latency));
    put(result, MP_QSTR_supervision_timeout_10ms,
        mp_obj_new_int(params->supervision_timeout));
    return result;
}

static mp_obj_t link_diag_actual_object(
        const coffee_scale_link_diag_actual_t *actual) {
    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_interval_1_25ms, mp_obj_new_int(actual->interval));
    put(result, MP_QSTR_latency_events, mp_obj_new_int(actual->latency));
    put(result, MP_QSTR_supervision_timeout_10ms,
        mp_obj_new_int(actual->supervision_timeout));
    put(result, MP_QSTR_role, mp_obj_new_int(actual->role));
    put(result, MP_QSTR_security_flags,
        mp_obj_new_int(actual->security_flags));
    put(result, MP_QSTR_security_key_size,
        mp_obj_new_int(actual->security_key_size));
    return result;
}

static mp_obj_t link_diag_event_object(
        const coffee_scale_link_diag_event_t *event) {
    mp_obj_t result = mp_obj_new_dict(0);
    const char *kind = coffee_scale_link_diag_kind_name(event->kind);
    put(result, MP_QSTR_kind, mp_obj_new_str(kind, strlen(kind)));
    put(result, MP_QSTR_sequence, mp_obj_new_int_from_uint(event->sequence));
    put(result, MP_QSTR_time_us, mp_obj_new_int_from_ull(event->time_us));
    put(result, MP_QSTR_conn_handle, mp_obj_new_int(event->connection_handle));
    put(result, MP_QSTR_generation,
        mp_obj_new_int_from_uint(event->generation));
    put(result, MP_QSTR_status, mp_obj_new_int(event->status));
    if (event->kind == COFFEE_SCALE_LINK_DIAG_TERMINATE_ATTEMPT) {
        const char *origin = coffee_scale_link_diag_origin_name(event->origin);
        put(result, MP_QSTR_origin, mp_obj_new_str(origin, strlen(origin)));
        put(result, MP_QSTR_requested_reason,
            mp_obj_new_int(event->requested_reason));
        put(result, MP_QSTR_return_code, mp_obj_new_int(event->status));
    }
    if (event->kind == COFFEE_SCALE_LINK_DIAG_DISCONNECT ||
        event->kind == COFFEE_SCALE_LINK_DIAG_TERMINATE_FAILURE) {
        bool matched = (event->flags &
            COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED) != 0;
        put(result, MP_QSTR_termination_matched, mp_obj_new_bool(matched));
        if (matched) {
            const char *origin = coffee_scale_link_diag_origin_name(
                event->correlated_origin);
            put(result, MP_QSTR_termination_origin,
                mp_obj_new_str(origin, strlen(origin)));
            put(result, MP_QSTR_termination_reason,
                mp_obj_new_int(event->correlated_reason));
            put(result, MP_QSTR_termination_sequence,
                mp_obj_new_int_from_uint(event->cause_sequence));
        }
    }
    if (event->flags & COFFEE_SCALE_LINK_DIAG_ACTUAL_VALID) {
        put(result, MP_QSTR_actual,
            link_diag_actual_object(&event->data.actual));
    }
    if (event->flags & COFFEE_SCALE_LINK_DIAG_PEER_PARAMS_VALID) {
        put(result, MP_QSTR_peer_params,
            link_diag_params_object(&event->data.update_request.peer));
    }
    if (event->flags & COFFEE_SCALE_LINK_DIAG_SELF_PARAMS_VALID) {
        put(result, MP_QSTR_self_params,
            link_diag_params_object(&event->data.update_request.self));
    }
    return result;
}

static mp_obj_t link_diagnostics_object(
        const coffee_scale_link_diag_snapshot_t *snapshot) {
    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_capacity,
        mp_obj_new_int(COFFEE_SCALE_LINK_DIAG_CAPACITY));
    put(result, MP_QSTR_count, mp_obj_new_int(snapshot->count));
    put(result, MP_QSTR_overwritten,
        mp_obj_new_int_from_uint(snapshot->overwritten));
    put(result, MP_QSTR_next_sequence,
        mp_obj_new_int_from_uint(snapshot->next_sequence));
    mp_obj_t events = mp_obj_new_list(0, NULL);
    for (uint8_t index = 0; index < snapshot->count; index++) {
        mp_obj_list_append(events,
            link_diag_event_object(&snapshot->events[index]));
    }
    put(result, MP_QSTR_events, events);

    mp_obj_t pending = mp_obj_new_dict(0);
    put(pending, MP_QSTR_active, mp_obj_new_bool(snapshot->pending_active));
    if (snapshot->pending_active) {
        const char *origin = coffee_scale_link_diag_origin_name(
            snapshot->pending_origin);
        put(pending, MP_QSTR_origin, mp_obj_new_str(origin, strlen(origin)));
        put(pending, MP_QSTR_requested_reason,
            mp_obj_new_int(snapshot->pending_reason));
        put(pending, MP_QSTR_conn_handle,
            mp_obj_new_int(snapshot->pending_connection_handle));
        put(pending, MP_QSTR_generation,
            mp_obj_new_int_from_uint(snapshot->pending_generation));
        put(pending, MP_QSTR_sequence,
            mp_obj_new_int_from_uint(snapshot->pending_sequence));
    }
    put(result, MP_QSTR_pending_termination, pending);
    return result;
}
