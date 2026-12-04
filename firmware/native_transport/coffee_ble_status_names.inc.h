static void put(mp_obj_t dict, qstr key, mp_obj_t value) {
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), value);
}

static mp_obj_t state_name(coffee_scale_owner_state_t state) {
    const char *name = "failed";
    switch (state) {
        case COFFEE_SCALE_DISABLED: name = "disabled"; break;
        case COFFEE_SCALE_QUEUED: name = "starting"; break;
        case COFFEE_SCALE_STARTING: name = "initializing"; break;
        case COFFEE_SCALE_HOST_SYNC: name = "host_sync"; break;
        case COFFEE_SCALE_SCANNING: name = "scanning"; break;
        case COFFEE_SCALE_SELECTABLE: name = "selectable"; break;
        case COFFEE_SCALE_CONNECTING: name = "connecting"; break;
        case COFFEE_SCALE_DISCOVERING: name = "discovering"; break;
        case COFFEE_SCALE_SUBSCRIBING: name = "subscribing"; break;
        case COFFEE_SCALE_READY: name = "ready"; break;
        case COFFEE_SCALE_RECONNECTING: name = "reconnecting"; break;
        case COFFEE_SCALE_FAILED: name = "unavailable_until_reboot"; break;
    }
    return mp_obj_new_str(name, strlen(name));
}

static mp_obj_t stage_name(coffee_scale_owner_stage_t stage) {
    const char *name = "none";
    switch (stage) {
        case COFFEE_SCALE_STAGE_NONE: name = "none"; break;
        case COFFEE_SCALE_STAGE_MANAGER_TASK: name = "manager_task"; break;
        case COFFEE_SCALE_STAGE_NIMBLE_INIT: name = "nimble_init"; break;
        case COFFEE_SCALE_STAGE_HOST_TASK: name = "host_task"; break;
        case COFFEE_SCALE_STAGE_HOST_SYNC: name = "host_sync"; break;
        case COFFEE_SCALE_STAGE_SCAN: name = "scan"; break;
        case COFFEE_SCALE_STAGE_CONNECT: name = "connect"; break;
        case COFFEE_SCALE_STAGE_MTU_EXCHANGE: name = "mtu_exchange"; break;
        case COFFEE_SCALE_STAGE_SERVICE_DISCOVERY: name = "service_discovery"; break;
        case COFFEE_SCALE_STAGE_CHARACTERISTIC_DISCOVERY: name = "characteristic_discovery"; break;
        case COFFEE_SCALE_STAGE_CCCD_DISCOVERY: name = "cccd_discovery"; break;
        case COFFEE_SCALE_STAGE_SUBSCRIBE: name = "subscribe"; break;
        case COFFEE_SCALE_STAGE_NOTIFY: name = "notify"; break;
        case COFFEE_SCALE_STAGE_TARE_WRITE: name = "tare_write"; break;
        case COFFEE_SCALE_STAGE_CONNECT_CALL: name = "connect_call"; break;
        case COFFEE_SCALE_STAGE_CONNECT_EVENT: name = "connect_event"; break;
    }
    return mp_obj_new_str(name, strlen(name));
}

static const char *gatt_phase_name(gatt_phase_t phase) {
    switch (phase) {
        case GATT_NONE: return "none";
        case GATT_MTU: return "mtu";
        case GATT_SERVICE: return "service";
        case GATT_ALL_CHARACTERISTICS: return "characteristics";
        case GATT_CCCD: return "cccd";
        case GATT_SUBSCRIBE: return "subscribe";
        case GATT_READY: return "ready";
    }
    return "unknown";
}

static const char *notify_reason_name(notify_reason_t reason) {
    switch (reason) {
        case NOTIFY_REASON_NONE: return "none";
        case NOTIFY_REASON_NOT_READY: return "not_ready";
        case NOTIFY_REASON_CONNECTION: return "wrong_connection";
        case NOTIFY_REASON_ATTRIBUTE: return "wrong_attribute";
        case NOTIFY_REASON_NULL_MBUF: return "null_mbuf";
        case NOTIFY_REASON_COPY_FAILURE: return "copy_failure";
        case NOTIFY_REASON_HANDOFF_FULL: return "handoff_full";
    }
    return "unknown";
}

static const char *tare_state_string(tare_state_t state) {
    switch (state) {
        case TARE_NONE: return "none";
        case TARE_QUEUED: return "queued";
        case TARE_SUBMITTED: return "submitted";
        case TARE_TRANSPORT_COMPLETE: return "transport_complete";
        case TARE_VERIFIED: return "verified";
        case TARE_UNKNOWN: return "unknown";
    }
    return "unknown";
}
