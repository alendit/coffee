bool coffee_control_request_ledger_reset(
    coffee_control_request_ledger_t *ledger, const char *session_id) {
    if (ledger == NULL || !identity_valid(session_id,
            COFFEE_CONTROL_SESSION_ID_BYTES)) return false;
    memset(ledger, 0, sizeof(*ledger));
    memcpy(ledger->session_id, session_id, strlen(session_id) + 1U);
    return true;
}

coffee_control_request_receipt_t *coffee_control_request_find(
    coffee_control_request_ledger_t *ledger, const char *session_id,
    uint32_t request_id) {
    if (ledger == NULL || !identity_valid(session_id,
            COFFEE_CONTROL_SESSION_ID_BYTES) || request_id == 0 ||
        !identity_equal(ledger->session_id, session_id)) return NULL;
    for (unsigned i = 0; i < COFFEE_CONTROL_REQUEST_RECEIPTS; i++) {
        coffee_control_request_receipt_t *receipt = &ledger->receipts[i];
        if (receipt->valid && receipt->request_id == request_id) return receipt;
    }
    return NULL;
}

coffee_control_request_result_t coffee_control_request_begin(
    coffee_control_request_ledger_t *ledger, const char *session_id,
    uint8_t operation, uint32_t request_id, const uint8_t fingerprint[32],
    coffee_control_request_receipt_t **receipt_out) {
    if (receipt_out != NULL) *receipt_out = NULL;
    if (ledger == NULL || fingerprint == NULL || request_id == 0 ||
        receipt_out == NULL) {
        return COFFEE_CONTROL_REQUEST_CONFLICT;
    }
    if (!identity_valid(session_id, COFFEE_CONTROL_SESSION_ID_BYTES) ||
        !identity_equal(ledger->session_id, session_id)) {
        return COFFEE_CONTROL_REQUEST_SESSION;
    }
    coffee_control_request_receipt_t *prior =
        coffee_control_request_find(ledger, session_id, request_id);
    if (prior != NULL) {
        if (prior->operation != operation ||
            memcmp(prior->fingerprint, fingerprint, 32) != 0) {
            return COFFEE_CONTROL_REQUEST_CONFLICT;
        }
        *receipt_out = prior;
        return COFFEE_CONTROL_REQUEST_DUPLICATE;
    }
    if (request_id <= ledger->watermark) {
        return COFFEE_CONTROL_REQUEST_TOO_OLD;
    }
    coffee_control_request_receipt_t *receipt =
        &ledger->receipts[ledger->next];
    memset(receipt, 0, sizeof(*receipt));
    receipt->valid = true;
    receipt->operation = operation;
    receipt->state = 1;
    receipt->direction = UINT8_MAX;
    receipt->request_id = request_id;
    memcpy(receipt->fingerprint, fingerprint, 32);
    ledger->next = (uint8_t)((ledger->next + 1U) %
        COFFEE_CONTROL_REQUEST_RECEIPTS);
    ledger->watermark = request_id;
    *receipt_out = receipt;
    return COFFEE_CONTROL_REQUEST_NEW;
}
