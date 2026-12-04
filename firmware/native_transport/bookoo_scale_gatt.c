#include "bookoo_scale_gatt.h"

#include <string.h>

void coffee_scale_gatt_init(coffee_scale_gatt_t *gatt,
                            uint16_t service_uuid, uint16_t notify_uuid,
                            uint16_t command_uuid, uint16_t cccd_uuid) {
    if (gatt == NULL) return;
    memset(gatt, 0, sizeof(*gatt));
    gatt->service_uuid = service_uuid;
    gatt->notify_uuid = notify_uuid;
    gatt->command_uuid = command_uuid;
    gatt->cccd_uuid = cccd_uuid;
}

void coffee_scale_gatt_mtu_evidence_reset(
        coffee_scale_gatt_mtu_evidence_t *evidence) {
    if (evidence != NULL) memset(evidence, 0, sizeof(*evidence));
}

bool coffee_scale_gatt_mtu_evidence_record(
        coffee_scale_gatt_mtu_evidence_t *evidence, uint16_t connection,
        uint32_t generation, uint32_t current_generation, uint16_t cid,
        uint16_t att_cid, int status, uint16_t mtu, uint16_t minimum_mtu,
        uint64_t observed_us) {
    if (evidence == NULL || generation == 0 ||
        generation != current_generation || cid != att_cid || status != 0 ||
        mtu < minimum_mtu) return false;
    if (evidence->valid) {
        return evidence->connection == connection &&
            evidence->generation == generation && evidence->cid == cid &&
            evidence->mtu == mtu;
    }
    evidence->valid = true;
    evidence->connection = connection;
    evidence->generation = generation;
    evidence->cid = cid;
    evidence->mtu = mtu;
    evidence->observed_us = observed_us;
    return true;
}

bool coffee_scale_gatt_mtu_evidence_matches(
        const coffee_scale_gatt_mtu_evidence_t *evidence,
        uint16_t connection, uint32_t generation, uint16_t att_cid,
        uint16_t minimum_mtu) {
    return evidence != NULL && evidence->valid && generation != 0 &&
        evidence->connection == connection &&
        evidence->generation == generation && evidence->cid == att_cid &&
        evidence->mtu >= minimum_mtu;
}

static int fail(coffee_scale_gatt_t *gatt, int status) {
    gatt->phase = COFFEE_SCALE_GATT_FAILED;
    return status == 0 ? -1 : status;
}

static void fail_setup(coffee_scale_gatt_t *gatt, int status) {
    gatt->phase = COFFEE_SCALE_GATT_FAILED;
    gatt->setup_phase = COFFEE_SCALE_GATT_SETUP_FAILED;
    gatt->setup_deadline_us = 0;
    gatt->setup_error = status == 0 ? -1 : status;
}

static bool setup_prepare(coffee_scale_gatt_t *gatt, uint16_t connection,
                          uint32_t connection_generation, uint64_t now_us,
                          uint64_t timeout_us) {
    if (gatt == NULL || connection_generation == 0 || timeout_us == 0 ||
        gatt->setup_phase != COFFEE_SCALE_GATT_SETUP_IDLE) return false;
    gatt->connection = connection;
    gatt->connection_generation = connection_generation;
    gatt->setup_phase = COFFEE_SCALE_GATT_SETUP_MTU_PENDING;
    gatt->setup_deadline_us = now_us > UINT64_MAX - timeout_us ?
        UINT64_MAX : now_us + timeout_us;
    gatt->negotiated_mtu = 0;
    gatt->setup_error = 0;
    return true;
}

int coffee_scale_gatt_setup_begin(coffee_scale_gatt_t *gatt,
                                  uint16_t connection,
                                  uint32_t connection_generation,
                                  uint64_t now_us, uint64_t timeout_us,
                                  const coffee_scale_gatt_ops_t *ops) {
    if (ops == NULL || ops->exchange_mtu == NULL ||
        !setup_prepare(gatt, connection, connection_generation, now_us,
                       timeout_us)) return -1;
    int result = ops->exchange_mtu(ops->context, connection,
                                  connection_generation);
    if (result != 0) fail_setup(gatt, result);
    return result;
}

int coffee_scale_gatt_setup_begin_wait_peer_mtu(
        coffee_scale_gatt_t *gatt, uint16_t connection,
        uint32_t connection_generation, uint64_t now_us, uint64_t timeout_us,
        int already_error, const coffee_scale_gatt_ops_t *ops) {
    if (ops == NULL || ops->exchange_mtu == NULL || already_error == 0 ||
        !setup_prepare(gatt, connection, connection_generation, now_us,
                       timeout_us)) return -1;
    int result = ops->exchange_mtu(ops->context, connection,
                                  connection_generation);
    if (result == already_error) {
        /* The completed GAP MTU event may be delivered just after this API
         * returns. Keep the original setup deadline while waiting for it. */
        gatt->setup_phase = COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING;
        return 0;
    }
    if (result != 0) fail_setup(gatt, result);
    return result;
}

static int begin_service_discovery(coffee_scale_gatt_t *gatt,
                                   const coffee_scale_gatt_ops_t *ops) {
    if (gatt == NULL || ops == NULL || ops->discover_service == NULL ||
        gatt->setup_phase != COFFEE_SCALE_GATT_SETUP_DISCOVERY_READY) {
        return -1;
    }
    gatt->setup_phase = COFFEE_SCALE_GATT_SETUP_DISCOVERY_STARTED;
    gatt->phase = COFFEE_SCALE_GATT_SERVICE;
    gatt->service_start = 0;
    gatt->service_end = 0;
    gatt->notify_definition = 0;
    gatt->notify_value = 0;
    gatt->notify_end = 0;
    gatt->command_definition = 0;
    gatt->command_value = 0;
    gatt->command_end = 0;
    gatt->command_cccd = 0;
    gatt->command_notify_supported = false;
    gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_IDLE;
    gatt->command_probe_request_id = 0;
    gatt->cccd = 0;
    int status = ops->discover_service(ops->context, gatt->connection,
        gatt->connection_generation);
    if (status != 0) gatt->setup_error = status;
    return status == 0 ? 0 : fail(gatt, status);
}

static coffee_scale_gatt_setup_result_t setup_apply_mtu_result(
    coffee_scale_gatt_t *gatt, uint16_t connection,
    uint32_t connection_generation, uint64_t completed_us, int status,
    uint16_t mtu, uint16_t minimum_mtu, int invalid_mtu_error,
    int timeout_error, bool peer_pending,
    const coffee_scale_gatt_ops_t *ops) {
    coffee_scale_gatt_setup_phase_t expected_phase = peer_pending ?
        COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING :
        COFFEE_SCALE_GATT_SETUP_MTU_PENDING;
    if (gatt == NULL || gatt->setup_phase != expected_phase ||
        gatt->connection != connection ||
        gatt->connection_generation != connection_generation) {
        return COFFEE_SCALE_GATT_SETUP_RESULT_STALE;
    }
    if (completed_us >= gatt->setup_deadline_us) {
        fail_setup(gatt, timeout_error);
        return COFFEE_SCALE_GATT_SETUP_RESULT_FAILED;
    }
    if (status != 0) {
        fail_setup(gatt, status);
        return COFFEE_SCALE_GATT_SETUP_RESULT_FAILED;
    }
    if (mtu < minimum_mtu) {
        fail_setup(gatt, invalid_mtu_error);
        return COFFEE_SCALE_GATT_SETUP_RESULT_FAILED;
    }
    gatt->negotiated_mtu = mtu;
    gatt->setup_error = 0;
    gatt->setup_deadline_us = 0;
    gatt->setup_phase = COFFEE_SCALE_GATT_SETUP_DISCOVERY_READY;
    if (begin_service_discovery(gatt, ops) != 0) {
        fail_setup(gatt, gatt->setup_error);
        return COFFEE_SCALE_GATT_SETUP_RESULT_FAILED;
    }
    return COFFEE_SCALE_GATT_SETUP_RESULT_DISCOVERY_STARTED;
}

coffee_scale_gatt_setup_result_t coffee_scale_gatt_setup_mtu_result(
        coffee_scale_gatt_t *gatt, uint16_t connection,
        uint32_t connection_generation, uint64_t completed_us, int status,
        uint16_t mtu, uint16_t minimum_mtu, int invalid_mtu_error,
        int timeout_error, const coffee_scale_gatt_ops_t *ops) {
    return setup_apply_mtu_result(gatt, connection, connection_generation,
        completed_us, status, mtu, minimum_mtu, invalid_mtu_error,
        timeout_error, false, ops);
}

coffee_scale_gatt_setup_result_t coffee_scale_gatt_setup_peer_mtu_result(
        coffee_scale_gatt_t *gatt, uint16_t connection,
        uint32_t connection_generation,
        const coffee_scale_gatt_mtu_evidence_t *evidence, uint16_t att_cid,
        uint16_t minimum_mtu, int invalid_mtu_error, int timeout_error,
        const coffee_scale_gatt_ops_t *ops) {
    if (gatt == NULL ||
        gatt->setup_phase != COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING ||
        !coffee_scale_gatt_mtu_evidence_matches(evidence, connection,
            connection_generation, att_cid, minimum_mtu)) {
        return COFFEE_SCALE_GATT_SETUP_RESULT_STALE;
    }
    return setup_apply_mtu_result(gatt, connection, connection_generation,
        evidence->observed_us, 0, evidence->mtu, minimum_mtu,
        invalid_mtu_error, timeout_error, true, ops);
}

static int setup_begin_with_completed_mtu(
        coffee_scale_gatt_t *gatt, uint16_t connection,
        uint32_t connection_generation, uint64_t now_us, uint64_t timeout_us,
        const coffee_scale_gatt_mtu_evidence_t *evidence, uint16_t att_cid,
        uint16_t minimum_mtu, int invalid_mtu_error, int timeout_error,
        const coffee_scale_gatt_ops_t *ops) {
    if (ops == NULL || ops->discover_service == NULL ||
        !coffee_scale_gatt_mtu_evidence_matches(evidence, connection,
            connection_generation, att_cid, minimum_mtu) ||
        !setup_prepare(gatt, connection, connection_generation, now_us,
                       timeout_us)) return -1;
    coffee_scale_gatt_setup_result_t result =
        coffee_scale_gatt_setup_mtu_result(gatt, connection,
            connection_generation, now_us, 0, evidence->mtu, minimum_mtu,
            invalid_mtu_error, timeout_error, ops);
    return result == COFFEE_SCALE_GATT_SETUP_RESULT_DISCOVERY_STARTED ? 0 :
        gatt->setup_error;
}

int coffee_scale_gatt_setup_begin_peer_mtu(
        coffee_scale_gatt_t *gatt, uint16_t connection,
        uint32_t connection_generation, uint64_t now_us, uint64_t timeout_us,
        const coffee_scale_gatt_mtu_evidence_t *evidence, uint16_t att_cid,
        uint16_t minimum_mtu, int invalid_mtu_error, int timeout_error,
        const coffee_scale_gatt_ops_t *ops) {
    return setup_begin_with_completed_mtu(gatt, connection,
        connection_generation, now_us, timeout_us, evidence, att_cid,
        minimum_mtu, invalid_mtu_error, timeout_error, ops);
}

bool coffee_scale_gatt_setup_expire(coffee_scale_gatt_t *gatt,
                                    uint64_t now_us, int timeout_error) {
    if (gatt == NULL ||
        (gatt->setup_phase != COFFEE_SCALE_GATT_SETUP_MTU_PENDING &&
         gatt->setup_phase != COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING) ||
        gatt->setup_deadline_us == 0 || now_us < gatt->setup_deadline_us) {
        return false;
    }
    fail_setup(gatt, timeout_error);
    return true;
}

int coffee_scale_gatt_service_event(coffee_scale_gatt_t *gatt, int status,
                                    int done_status, uint16_t uuid,
                                    uint16_t start, uint16_t end,
                                    const coffee_scale_gatt_ops_t *ops) {
    if (gatt == NULL || ops == NULL ||
        gatt->phase != COFFEE_SCALE_GATT_SERVICE) return -1;
    if (status == 0) {
        if (uuid == gatt->service_uuid && start != 0 && end >= start) {
            gatt->service_start = start;
            gatt->service_end = end;
        }
        return 0;
    }
    if (status != done_status || gatt->service_start == 0 ||
        gatt->service_end < gatt->service_start ||
        ops->discover_characteristics == NULL) return fail(gatt, status);
    gatt->phase = COFFEE_SCALE_GATT_CHARACTERISTICS;
    int result = ops->discover_characteristics(ops->context, gatt->connection,
        gatt->connection_generation, gatt->service_start, gatt->service_end);
    return result == 0 ? 0 : fail(gatt, result);
}

int coffee_scale_gatt_characteristic_event(
    coffee_scale_gatt_t *gatt, int status, int done_status, uint16_t uuid,
    uint16_t definition, uint16_t value, uint16_t properties,
    uint16_t notify_property, uint16_t write_property,
    const coffee_scale_gatt_ops_t *ops) {
    if (gatt == NULL || ops == NULL ||
        gatt->phase != COFFEE_SCALE_GATT_CHARACTERISTICS) return -1;
    if (status == 0) {
        if (definition == 0 || value == 0 || value <= definition) {
            return fail(gatt, -1);
        }
        if (uuid == gatt->notify_uuid) {
            if ((properties & notify_property) == 0) return fail(gatt, -1);
            gatt->notify_definition = definition;
            gatt->notify_value = value;
        } else if (uuid == gatt->command_uuid) {
            if ((properties & write_property) == 0) return fail(gatt, -1);
            gatt->command_definition = definition;
            gatt->command_value = value;
            gatt->command_notify_supported =
                (properties & notify_property) != 0;
        }
        if (gatt->notify_definition != 0 &&
            definition > gatt->notify_definition &&
            (gatt->notify_end == 0 || definition - 1U < gatt->notify_end)) {
            gatt->notify_end = (uint16_t)(definition - 1U);
        }
        if (gatt->command_definition != 0 &&
            definition > gatt->command_definition &&
            (gatt->command_end == 0 ||
             definition - 1U < gatt->command_end)) {
            gatt->command_end = (uint16_t)(definition - 1U);
        }
        return 0;
    }
    if (status != done_status || gatt->notify_value == 0 ||
        gatt->command_value == 0 || ops->discover_descriptors == NULL) {
        return fail(gatt, status);
    }
    if (gatt->notify_end == 0) gatt->notify_end = gatt->service_end;
    if (gatt->command_end == 0) gatt->command_end = gatt->service_end;
    /* NimBLE expects the characteristic VALUE handle. The API searches after
     * it and reports that same value handle to the descriptor callback. */
    if (gatt->notify_value > gatt->notify_end) return fail(gatt, -1);
    gatt->phase = COFFEE_SCALE_GATT_DESCRIPTORS;
    int result = ops->discover_descriptors(ops->context, gatt->connection,
        gatt->connection_generation, gatt->notify_value, gatt->notify_end, 0);
    return result == 0 ? 0 : fail(gatt, result);
}

int coffee_scale_gatt_descriptor_event(coffee_scale_gatt_t *gatt, int status,
                                       int done_status, uint16_t source_value,
                                       uint16_t uuid, uint16_t handle,
                                       const coffee_scale_gatt_ops_t *ops) {
    if (gatt == NULL || ops == NULL ||
        gatt->phase != COFFEE_SCALE_GATT_DESCRIPTORS) return -1;
    if (status == 0) {
        if (source_value == gatt->notify_value && uuid == gatt->cccd_uuid &&
            handle > gatt->notify_value && handle <= gatt->notify_end) {
            gatt->cccd = handle;
        }
        return 0;
    }
    if (status != done_status || gatt->cccd == 0 || ops->write_cccd == NULL) {
        return fail(gatt, status);
    }
    gatt->phase = COFFEE_SCALE_GATT_SUBSCRIBING;
    int result = ops->write_cccd(ops->context, gatt->connection,
        gatt->connection_generation, gatt->cccd, 0);
    return result == 0 ? 0 : fail(gatt, result);
}

int coffee_scale_gatt_command_probe_begin(coffee_scale_gatt_t *gatt,
                                          uint32_t request_id,
                                          const coffee_scale_gatt_ops_t *ops) {
    if (gatt == NULL || ops == NULL || request_id == 0 ||
        gatt->phase != COFFEE_SCALE_GATT_READY ||
        !gatt->command_notify_supported || gatt->command_value == 0 ||
        gatt->command_end < gatt->command_value ||
        ops->discover_descriptors == NULL || ops->write_cccd == NULL) {
        return -1;
    }
    gatt->command_cccd = 0;
    gatt->command_probe_request_id = request_id;
    gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_DISCOVERING;
    int result = ops->discover_descriptors(ops->context, gatt->connection,
        gatt->connection_generation, gatt->command_value, gatt->command_end,
        request_id);
    if (result != 0) {
        gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_FAILED;
    }
    return result;
}

int coffee_scale_gatt_command_probe_descriptor_event(
    coffee_scale_gatt_t *gatt, int status, int done_status,
    uint16_t source_value, uint16_t uuid, uint16_t handle,
    uint32_t request_id, const coffee_scale_gatt_ops_t *ops) {
    if (gatt == NULL || ops == NULL ||
        gatt->command_probe_phase !=
            COFFEE_SCALE_GATT_COMMAND_PROBE_DISCOVERING ||
        gatt->command_probe_request_id != request_id) return -1;
    if (status == 0) {
        if (source_value == gatt->command_value &&
            uuid == gatt->cccd_uuid && handle > gatt->command_value &&
            handle <= gatt->command_end) {
            gatt->command_cccd = handle;
        }
        return 0;
    }
    if (status != done_status || gatt->command_cccd == 0) {
        gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_FAILED;
        return status == done_status ? -1 : status;
    }

    gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_SUBSCRIBING;
    int result = ops->write_cccd(ops->context, gatt->connection,
        gatt->connection_generation, gatt->command_cccd, request_id);
    if (result != 0) {
        gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_FAILED;
    }
    return result;
}

bool coffee_scale_gatt_command_probe_subscription_result(
    coffee_scale_gatt_t *gatt, uint32_t request_id, int status) {
    if (gatt == NULL || gatt->command_probe_request_id != request_id ||
        gatt->command_probe_phase !=
            COFFEE_SCALE_GATT_COMMAND_PROBE_SUBSCRIBING || status != 0) {
        if (gatt != NULL && gatt->command_probe_request_id == request_id &&
            gatt->command_probe_phase ==
                COFFEE_SCALE_GATT_COMMAND_PROBE_SUBSCRIBING) {
            gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_FAILED;
        }
        return false;
    }
    gatt->command_probe_phase = COFFEE_SCALE_GATT_COMMAND_PROBE_COMPLETE;
    return true;
}

bool coffee_scale_gatt_subscription_result(coffee_scale_gatt_t *gatt,
                                           int status) {
    if (gatt == NULL || gatt->phase != COFFEE_SCALE_GATT_SUBSCRIBING ||
        status != 0) {
        if (gatt != NULL && gatt->phase == COFFEE_SCALE_GATT_SUBSCRIBING) {
            gatt->phase = COFFEE_SCALE_GATT_FAILED;
        }
        return false;
    }
    gatt->phase = COFFEE_SCALE_GATT_READY;
    return true;
}

coffee_scale_gatt_notify_route_t coffee_scale_gatt_notification_route(
    const coffee_scale_gatt_t *gatt, uint16_t connection,
    uint16_t attribute, bool has_mbuf) {
    if (gatt == NULL || gatt->phase != COFFEE_SCALE_GATT_READY)
        return COFFEE_SCALE_GATT_NOTIFY_NOT_READY;
    if (connection != gatt->connection)
        return COFFEE_SCALE_GATT_NOTIFY_WRONG_CONNECTION;
    if (attribute != gatt->notify_value)
        return COFFEE_SCALE_GATT_NOTIFY_WRONG_ATTRIBUTE;
    if (!has_mbuf) return COFFEE_SCALE_GATT_NOTIFY_NO_MBUF;
    return COFFEE_SCALE_GATT_NOTIFY_ACCEPTED;
}

bool coffee_scale_gatt_notification_matches(const coffee_scale_gatt_t *gatt,
                                            uint16_t connection,
                                            uint16_t attribute) {
    return coffee_scale_gatt_notification_route(gatt, connection,
        attribute, true) == COFFEE_SCALE_GATT_NOTIFY_ACCEPTED;
}

void coffee_scale_diag_probe_init(coffee_scale_diag_probe_t *probe) {
    if (probe != NULL) memset(probe, 0, sizeof(*probe));
}

static bool diag_probe_terminal(coffee_scale_diag_probe_state_t state) {
    return state == COFFEE_SCALE_DIAG_STATE_IDLE ||
        state == COFFEE_SCALE_DIAG_STATE_COMPLETE ||
        state == COFFEE_SCALE_DIAG_STATE_FAILED ||
        state == COFFEE_SCALE_DIAG_STATE_UNKNOWN;
}

bool coffee_scale_diag_probe_admit(coffee_scale_diag_probe_t *probe,
                                   coffee_scale_diag_probe_kind_t kind,
                                   uint32_t request_id, uint16_t connection,
                                   uint32_t generation) {
    if (probe == NULL || (kind != COFFEE_SCALE_DIAG_PROBE_MTU &&
        kind != COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS) ||
        request_id == 0 || !diag_probe_terminal(probe->state)) return false;
    probe->kind = kind;
    probe->state = COFFEE_SCALE_DIAG_STATE_QUEUED;
    probe->request_id = request_id;
    probe->generation = generation;
    probe->connection = connection;
    probe->status = 0;
    probe->value = 0;
    return true;
}

bool coffee_scale_diag_probe_start(coffee_scale_diag_probe_t *probe,
                                   uint32_t request_id) {
    if (probe == NULL || probe->request_id != request_id ||
        probe->state != COFFEE_SCALE_DIAG_STATE_QUEUED) return false;
    probe->state = COFFEE_SCALE_DIAG_STATE_PENDING;
    return true;
}

bool coffee_scale_diag_probe_reject(coffee_scale_diag_probe_t *probe,
                                    uint32_t request_id, int32_t status) {
    if (probe == NULL || probe->request_id != request_id ||
        probe->state != COFFEE_SCALE_DIAG_STATE_QUEUED) return false;
    probe->state = COFFEE_SCALE_DIAG_STATE_FAILED;
    probe->status = status;
    probe->value = 0;
    return true;
}

bool coffee_scale_diag_probe_matches(const coffee_scale_diag_probe_t *probe,
                                     uint32_t request_id,
                                     uint16_t connection,
                                     uint32_t generation) {
    return probe != NULL && probe->state == COFFEE_SCALE_DIAG_STATE_PENDING &&
        probe->request_id == request_id &&
        probe->connection == connection && probe->generation == generation;
}

bool coffee_scale_diag_probe_finish(coffee_scale_diag_probe_t *probe,
                                    uint32_t request_id,
                                    uint16_t connection,
                                    uint32_t generation, int32_t status,
                                    uint16_t value) {
    if (!coffee_scale_diag_probe_matches(probe, request_id, connection,
                                         generation)) return false;
    probe->state = status == 0 ? COFFEE_SCALE_DIAG_STATE_COMPLETE :
                                 COFFEE_SCALE_DIAG_STATE_FAILED;
    probe->status = status;
    probe->value = value;
    return true;
}

bool coffee_scale_diag_probe_disconnect(coffee_scale_diag_probe_t *probe,
                                        uint16_t connection,
                                        uint32_t generation, int32_t status) {
    if (probe == NULL || probe->state != COFFEE_SCALE_DIAG_STATE_PENDING ||
        probe->connection != connection || probe->generation != generation) {
        return false;
    }
    probe->state = COFFEE_SCALE_DIAG_STATE_UNKNOWN;
    probe->status = status;
    return true;
}
