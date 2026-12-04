static void coffee_uart_copy_ota_id(mp_obj_t object, char output[65]) {
    size_t length = 0;
    const char *value = mp_obj_str_get_data(object, &length);
    if (length != 64) {
        mp_raise_ValueError(MP_ERROR_TEXT("OTA identities must be 64 hex digits"));
    }
    for (size_t i = 0; i < length; ++i) {
        if (!((value[i] >= '0' && value[i] <= '9') ||
              (value[i] >= 'a' && value[i] <= 'f'))) {
            mp_raise_ValueError(MP_ERROR_TEXT("OTA identities must be lowercase hex"));
        }
    }
    memcpy(output, value, length);
    output[length] = '\0';
}

static const char *ota_upload_state_name(uint8_t state) {
    switch (state) {
        case 0: return "idle";
        case 1: return "queued";
        case 2: return "receiving";
        case 3: return "verifying";
        case 4: return "staged";
        case 5: return "activating";
        case 6: return "rebooting";
        case 7: return "failed";
        case 8: return "confirmed";
        default: return "unknown";
    }
}

static mp_obj_t coffee_uart_ota_job_receipt(uint32_t job_id) {
    if (job_id == 0) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("native OTA operation was rejected"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_job_id, mp_obj_new_int_from_uint(job_id));
    dict_store(result, MP_QSTR_state, mp_obj_new_str("queued", 6));
    return result;
}

static mp_obj_t coffee_uart_ota_upload_begin(size_t n_args,
                                             const mp_obj_t *args) {
    char transaction_id[65], sha256[65], release_id[65];
    coffee_uart_copy_ota_id(args[0], transaction_id);
    mp_int_t size = mp_obj_get_int(args[1]);
    coffee_uart_copy_ota_id(args[2], sha256);
    coffee_uart_copy_ota_id(args[3], release_id);
    if (size <= 0 || size > COFFEE_OTA_MAIN_SLOT_BYTES) {
        mp_raise_ValueError(MP_ERROR_TEXT("firmware size exceeds main slot"));
    }
    return coffee_uart_ota_job_receipt(coffee_data_plane_ota_upload_begin(
        transaction_id, (uint32_t)size, sha256, release_id));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_ota_upload_begin_obj,
                                           4, 4, coffee_uart_ota_upload_begin);

static mp_obj_t coffee_uart_ota_candidate_restore(size_t n_args,
                                                  const mp_obj_t *args) {
    (void)n_args;
    char transaction_id[65], sha256[65], release_id[65];
    coffee_uart_copy_ota_id(args[0], transaction_id);
    mp_int_t size = mp_obj_get_int(args[1]);
    coffee_uart_copy_ota_id(args[2], sha256);
    coffee_uart_copy_ota_id(args[3], release_id);
    if (size <= 0 || size > COFFEE_OTA_MAIN_SLOT_BYTES) {
        mp_raise_ValueError(MP_ERROR_TEXT("firmware size exceeds main slot"));
    }
    return coffee_uart_ota_job_receipt(
        coffee_data_plane_ota_candidate_restore(
            transaction_id, (uint32_t)size, sha256, release_id));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_ota_candidate_restore_obj, 4, 4,
    coffee_uart_ota_candidate_restore);

static mp_obj_t coffee_uart_ota_upload_stream(size_t n_args, const mp_obj_t *args) {
    char transaction_id[65];
    coffee_uart_copy_ota_id(args[0], transaction_id);
    mp_int_t offset = mp_obj_get_int(args[1]);
    mp_int_t socket_fd = mp_obj_get_int(args[2]);
    mp_buffer_info_t prefix;
    mp_get_buffer_raise(args[3], &prefix, MP_BUFFER_READ);
    mp_int_t length = mp_obj_get_int(args[4]);
    if (offset < 0 || offset > UINT32_MAX || socket_fd < 0 ||
            prefix.len > 512 || length < 1 || length > 1024 * 1024) {
        mp_raise_ValueError(MP_ERROR_TEXT("OTA stream is outside bounds"));
    }
    return coffee_uart_ota_job_receipt(coffee_data_plane_ota_upload_stream(
        transaction_id, (uint32_t)offset, (int)socket_fd, prefix.buf,
        (uint16_t)prefix.len, (uint32_t)length));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_ota_upload_stream_obj,
                                           5, 5, coffee_uart_ota_upload_stream);

static mp_obj_t coffee_uart_ota_upload_complete(mp_obj_t id_object) {
    char transaction_id[65];
    coffee_uart_copy_ota_id(id_object, transaction_id);
    return coffee_uart_ota_job_receipt(
        coffee_data_plane_ota_upload_complete(transaction_id));
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_ota_upload_complete_obj,
                                 coffee_uart_ota_upload_complete);

static mp_obj_t coffee_uart_ota_status(mp_obj_t id_object) {
    char transaction_id[65];
    const char *id = NULL;
    if (id_object != mp_const_none) {
        coffee_uart_copy_ota_id(id_object, transaction_id);
        id = transaction_id;
    }
    coffee_ota_upload_status_t status = {0};
    if (!coffee_data_plane_ota_status(id, &status)) {
        mp_raise_msg(&mp_type_KeyError, MP_ERROR_TEXT("unknown OTA transaction"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_transaction_id,
        status.transaction_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.transaction_id, strlen(status.transaction_id)));
    dict_store(result, MP_QSTR_sha256,
        status.sha256[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.sha256, strlen(status.sha256)));
    dict_store(result, MP_QSTR_release_id,
        status.release_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.release_id, strlen(status.release_id)));
    dict_store(result, MP_QSTR_previous_release_id,
        status.previous_release_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.previous_release_id,
                       strlen(status.previous_release_id)));
    dict_store(result, MP_QSTR_size, mp_obj_new_int_from_uint(status.size_bytes));
    dict_store(result, MP_QSTR_received, mp_obj_new_int_from_uint(status.received_bytes));
    dict_store(result, MP_QSTR_max_chunk_bytes, mp_obj_new_int(1024 * 1024));
    dict_store(result, MP_QSTR_write_batches, mp_obj_new_int_from_uint(status.write_batches));
    dict_store(result, MP_QSTR_write_total_us, mp_obj_new_int_from_ull(status.write_total_us));
    dict_store(result, MP_QSTR_write_max_us, mp_obj_new_int_from_ull(status.write_max_us));
    dict_store(result, MP_QSTR_journal_phase, mp_obj_new_int(status.journal_phase));
    dict_store(result, MP_QSTR_journal_generation,
        mp_obj_new_int_from_uint(status.journal_generation));
    if (status.backend == COFFEE_OTA_BACKEND_DUAL_SLOT) {
        dict_store(result, MP_QSTR_backend,
                   mp_obj_new_str("dual_slot", sizeof("dual_slot") - 1U));
        dict_store(result, MP_QSTR_generation,
                   mp_obj_new_int_from_uint(status.generation));
        dict_store(result, MP_QSTR_slot, mp_obj_new_int(status.slot));
        dict_store(result, MP_QSTR_authority_state,
                   mp_obj_new_int(status.authority_state));
        dict_store(result, MP_QSTR_good_slot,
                   mp_obj_new_int(status.good_slot));
    }
    dict_store(result, MP_QSTR_state,
        mp_obj_new_str(ota_upload_state_name(status.state),
                       strlen(ota_upload_state_name(status.state))));
    dict_store(result, MP_QSTR_error, status.error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.error, strlen(status.error)));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_ota_status_obj,
                                 coffee_uart_ota_status);

static mp_obj_t coffee_uart_ota_activate(mp_obj_t id_object,
                                         mp_obj_t machine_off_object) {
    char transaction_id[65];
    coffee_uart_copy_ota_id(id_object, transaction_id);
    if (machine_off_object != mp_const_true) {
        mp_raise_ValueError(MP_ERROR_TEXT("confirm machine is off before OTA"));
    }
    return coffee_uart_ota_job_receipt(coffee_data_plane_ota_activate(
        transaction_id, true));
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_ota_activate_obj,
                                 coffee_uart_ota_activate);

static const char *coffee_uart_usb_ota_poc_state_name(uint8_t state) {
    switch (state) {
        case COFFEE_USB_OTA_POC_GOOD: return "GOOD";
        case COFFEE_USB_OTA_POC_READY: return "READY";
        case COFFEE_USB_OTA_POC_PENDING: return "PENDING";
        case COFFEE_USB_OTA_POC_ROLLBACK: return "ROLLBACK";
        default: return "UNKNOWN";
    }
}

static mp_obj_t coffee_uart_usb_ota_poc_status(void) {
    coffee_usb_ota_poc_lookup_t lookup;
    coffee_usb_ota_poc_record_t record = {0};
    if (!coffee_data_plane_usb_ota_poc_status(&lookup, &record)) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("USB OTA POC status unavailable"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    const char *lookup_name = lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT ?
        "present" : lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT ?
        "absent" : lookup == COFFEE_USB_OTA_POC_LOOKUP_CORRUPT ?
        "corrupt" : "error";
    dict_store(result, MP_QSTR_lookup,
               mp_obj_new_str(lookup_name, strlen(lookup_name)));
    if (lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT) {
        dict_store(result, MP_QSTR_state,
            mp_obj_new_str(coffee_uart_usb_ota_poc_state_name(record.state),
                           strlen(coffee_uart_usb_ota_poc_state_name(record.state))));
        dict_store(result, MP_QSTR_generation,
                   mp_obj_new_int_from_uint(record.generation));
        dict_store(result, MP_QSTR_good_slot,
                   mp_obj_new_int(record.good_slot));
        dict_store(result, MP_QSTR_fail_candidate_boot,
                   mp_obj_new_bool(record.fail_candidate_boot != 0));
        mp_obj_t slots = mp_obj_new_list(0, NULL);
        for (uint8_t slot = 0; slot < COFFEE_USB_OTA_POC_SLOT_COUNT; ++slot) {
            const coffee_usb_ota_poc_slot_t *identity = &record.slots[slot];
            mp_obj_t item = mp_obj_new_dict(0);
            dict_store(item, MP_QSTR_size,
                       mp_obj_new_int_from_uint(identity->size_bytes));
            dict_store(item, MP_QSTR_sha256,
                identity->sha256[0] == '\0' ? mp_const_none :
                mp_obj_new_str(identity->sha256, strlen(identity->sha256)));
            dict_store(item, MP_QSTR_release_id,
                identity->release_id[0] == '\0' ? mp_const_none :
                mp_obj_new_str(identity->release_id,
                               strlen(identity->release_id)));
            mp_obj_list_append(slots, item);
        }
        dict_store(result, MP_QSTR_slots, slots);
        coffee_usb_ota_poc_diagnostics_t diagnostics = {0};
        if (!coffee_data_plane_usb_ota_poc_diagnostics(&diagnostics)) {
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC diagnostics unavailable"));
        }
        const char *timing_keys[] = {
            "recovery_entry_us", "recovery_mount_us", "recovery_copy_us",
            "recovery_select_us", "main_health_us",
        };
        const uint64_t timing_values[] = {
            diagnostics.recovery_entry_us, diagnostics.recovery_mount_us,
            diagnostics.recovery_copy_us, diagnostics.recovery_select_us,
            diagnostics.main_health_us,
        };
        mp_obj_t timing = mp_obj_new_dict(0);
        for (size_t index = 0; index < sizeof(timing_keys) /
                                        sizeof(timing_keys[0]); ++index) {
            mp_obj_t key = mp_obj_new_str(timing_keys[index],
                                          strlen(timing_keys[index]));
            mp_obj_t value = diagnostics.present_mask & (1U << index) ?
                mp_obj_new_int_from_ull(timing_values[index]) : mp_const_none;
            mp_obj_dict_store(timing, key, value);
        }
        dict_store(result, MP_QSTR_timing_us, timing);
        if (diagnostics.recovery_profile.valid == 1U) {
            const coffee_usb_ota_poc_recovery_profile_t *profile =
                &diagnostics.recovery_profile;
            mp_obj_t profile_object = mp_obj_new_dict(0);
            dict_store(profile_object, MP_QSTR_valid, mp_const_true);
            dict_store(profile_object, MP_QSTR_version,
                       mp_obj_new_int_from_uint(profile->version));
            dict_store(profile_object, MP_QSTR_source_generation,
                       mp_obj_new_int_from_uint(profile->source_generation));
            dict_store(profile_object, MP_QSTR_source_slot,
                       mp_obj_new_int(profile->source_slot));
            dict_store(profile_object, MP_QSTR_bytes_read,
                       mp_obj_new_int_from_uint(profile->bytes_read));
            dict_store(profile_object, MP_QSTR_bytes_written,
                       mp_obj_new_int_from_uint(profile->bytes_written));
            dict_store(profile_object, MP_QSTR_chunk_count,
                       mp_obj_new_int_from_uint(profile->chunk_count));
            dict_store(profile_object, MP_QSTR_yield_count,
                       mp_obj_new_int_from_uint(profile->yield_count));
            dict_store(profile_object, MP_QSTR_copy_total_us,
                       mp_obj_new_int_from_ull(profile->copy_total_us));
            dict_store(profile_object, MP_QSTR_erase_us,
                       mp_obj_new_int_from_ull(profile->erase_us));
            dict_store(profile_object, MP_QSTR_sd_read_us,
                       mp_obj_new_int_from_ull(profile->sd_read_us));
            dict_store(profile_object, MP_QSTR_sha_update_us,
                       mp_obj_new_int_from_ull(profile->sha_update_us));
            dict_store(profile_object, MP_QSTR_flash_write_us,
                       mp_obj_new_int_from_ull(profile->flash_write_us));
            dict_store(profile_object, MP_QSTR_yield_us,
                       mp_obj_new_int_from_ull(profile->yield_us));
            dict_store(result, MP_QSTR_recovery_profile, profile_object);
        } else {
            dict_store(result, MP_QSTR_recovery_profile, mp_const_none);
        }
    }
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_usb_ota_poc_status_obj,
                                 coffee_uart_usb_ota_poc_status);

static mp_obj_t coffee_uart_usb_ota_poc_provision(size_t n_args,
                                                  const mp_obj_t *args) {
    if (args[0] != mp_const_true) {
        mp_raise_ValueError(MP_ERROR_TEXT("confirm machine is off before OTA"));
    }
    mp_int_t size = mp_obj_get_int(args[1]);
    char sha256[65], release_id[65];
    coffee_uart_copy_ota_id(args[2], sha256);
    coffee_uart_copy_ota_id(args[3], release_id);
    if (size <= 0 || size > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES) {
        mp_raise_ValueError(MP_ERROR_TEXT("firmware size exceeds main slot"));
    }
    return coffee_uart_ota_job_receipt(
        coffee_data_plane_usb_ota_poc_provision(true, (uint32_t)size,
                                                sha256, release_id));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_usb_ota_poc_provision_obj, 4, 4,
    coffee_uart_usb_ota_poc_provision);

static mp_obj_t coffee_uart_usb_ota_poc_activate(mp_obj_t machine_off_object) {
    if (machine_off_object != mp_const_true) {
        mp_raise_ValueError(MP_ERROR_TEXT("confirm machine is off before OTA"));
    }
    return coffee_uart_ota_job_receipt(
        coffee_data_plane_usb_ota_poc_activate(true));
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_usb_ota_poc_activate_obj,
                                 coffee_uart_usb_ota_poc_activate);

static mp_obj_t coffee_uart_usb_ota_poc_activate_expected(
    size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    if (args[0] != mp_const_true) {
        mp_raise_ValueError(MP_ERROR_TEXT("confirm machine is off before OTA"));
    }
    mp_int_t generation = mp_obj_get_int(args[1]);
    mp_int_t slot = mp_obj_get_int(args[2]);
    mp_int_t size = mp_obj_get_int(args[3]);
    char sha256[65], release_id[65];
    coffee_uart_copy_ota_id(args[4], sha256);
    coffee_uart_copy_ota_id(args[5], release_id);
    if (generation <= 0 || generation > UINT32_MAX ||
        slot < 0 || slot >= COFFEE_USB_OTA_POC_SLOT_COUNT ||
        size <= 0 || size > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid dual-slot candidate identity"));
    }
    return coffee_uart_ota_job_receipt(
        coffee_data_plane_usb_ota_poc_activate_expected(true,
            (uint32_t)generation, (uint8_t)slot, (uint32_t)size,
            sha256, release_id));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_usb_ota_poc_activate_expected_obj, 6, 6,
    coffee_uart_usb_ota_poc_activate_expected);

static mp_obj_t coffee_uart_usb_ota_poc_http_receive_begin(
    size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    if (args[0] != mp_const_true) {
        mp_raise_ValueError(MP_ERROR_TEXT("confirm machine is off before OTA"));
    }
    mp_int_t size = mp_obj_get_int(args[1]);
    char sha256[65], release_id[65];
    coffee_uart_copy_ota_id(args[2], sha256);
    coffee_uart_copy_ota_id(args[3], release_id);
    if (size <= 0 || size > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES) {
        mp_raise_ValueError(MP_ERROR_TEXT("firmware size exceeds main slot"));
    }
    if (!coffee_data_plane_usb_ota_poc_http_receive_begin(
            true, (uint32_t)size, sha256, release_id)) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("dual-slot HTTP receive could not start"));
    }
    return coffee_uart_ota_status(mp_obj_new_str(sha256, strlen(sha256)));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_usb_ota_poc_http_receive_begin_obj, 4, 4,
    coffee_uart_usb_ota_poc_http_receive_begin);

static mp_obj_t coffee_uart_usb_ota_poc_http_receive_stream(
    size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    char transaction_id[65];
    coffee_uart_copy_ota_id(args[0], transaction_id);
    mp_int_t offset = mp_obj_get_int(args[1]);
    mp_int_t socket_fd = mp_obj_get_int(args[2]);
    mp_buffer_info_t prefix;
    mp_get_buffer_raise(args[3], &prefix, MP_BUFFER_READ);
    mp_int_t length = mp_obj_get_int(args[4]);
    if (offset < 0 || offset > UINT32_MAX || socket_fd < 0 ||
        prefix.len > 512 || length < 1 || length > 1024 * 1024 ||
        prefix.len > (size_t)length) {
        mp_raise_ValueError(MP_ERROR_TEXT("dual-slot HTTP body is outside bounds"));
    }
    return coffee_uart_ota_job_receipt(
        coffee_data_plane_usb_ota_poc_http_receive_stream(
            transaction_id, (uint32_t)offset, (int)socket_fd, prefix.buf,
            (uint16_t)prefix.len, (uint32_t)length));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_usb_ota_poc_http_receive_stream_obj, 5, 5,
    coffee_uart_usb_ota_poc_http_receive_stream);

static mp_obj_t coffee_uart_usb_ota_poc_http_receive_complete(
    mp_obj_t id_object) {
    char transaction_id[65];
    coffee_uart_copy_ota_id(id_object, transaction_id);
    if (!coffee_data_plane_usb_ota_poc_http_receive_complete(transaction_id)) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("dual-slot receive did not reach READY"));
    }
    return coffee_uart_ota_status(mp_obj_new_str(
        transaction_id, strlen(transaction_id)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_usb_ota_poc_http_receive_complete_obj,
                                 coffee_uart_usb_ota_poc_http_receive_complete);

static mp_obj_t coffee_uart_usb_ota_poc_http_receive_abort(
    mp_obj_t id_object) {
    char transaction_id[65];
    coffee_uart_copy_ota_id(id_object, transaction_id);
    return mp_obj_new_bool(
        coffee_data_plane_usb_ota_poc_http_receive_abort(transaction_id));
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_usb_ota_poc_http_receive_abort_obj,
                                 coffee_uart_usb_ota_poc_http_receive_abort);

static mp_obj_t coffee_uart_boot_confirm(mp_obj_t id_object) {
    char release_id[65];
    coffee_uart_copy_ota_id(id_object, release_id);
    return mp_obj_new_int_from_uint(
        coffee_data_plane_ota_confirm_boot(release_id));
}
