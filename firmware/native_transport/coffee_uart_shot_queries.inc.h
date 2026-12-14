static mp_obj_t coffee_uart_shot_page(size_t n_args, const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT("shot_page expects offset and limit"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_SHOT_PAGE;
    request.offset = shot_uint32(args[0], 0, 100000);
    request.limit = (uint16_t)shot_uint32(args[1], 1, COFFEE_SHOT_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_shot_page_obj,
    2, 2, coffee_uart_shot_page);

static uint64_t shot_statistics_uint64(mp_obj_t object) {
    if (!mp_obj_is_str(object)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "shot statistics timestamps must be decimal strings"));
    }
    size_t length = 0;
    const char *text = mp_obj_str_get_data(object, &length);
    if (length == 0 || length > 19) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "shot statistics integer is out of range"));
    }
    uint64_t value = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            mp_raise_ValueError(MP_ERROR_TEXT(
                "shot statistics integer must contain digits only"));
        }
        const uint8_t digit = (uint8_t)(text[i] - '0');
        if (value > ((uint64_t)INT64_MAX - digit) / 10U) {
            mp_raise_ValueError(MP_ERROR_TEXT(
                "shot statistics integer is out of range"));
        }
        value = value * 10U + digit;
    }
    return value;
}

static mp_obj_t coffee_uart_shot_statistics_page(
    size_t n_args, const mp_obj_t *args) {
    if (n_args != 6) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "shot_statistics_page expects range, snapshot, cursor, and limit"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE;
    request.payload.statistics_page.from_utc_us =
        (int64_t)shot_statistics_uint64(args[0]);
    request.payload.statistics_page.to_utc_us =
        (int64_t)shot_statistics_uint64(args[1]);
    if (args[2] != mp_const_none) {
        request.payload.statistics_page.has_snapshot = 1;
        request.payload.statistics_page.snapshot_rowid =
            (int64_t)shot_statistics_uint64(args[2]);
    }
    if (args[3] != mp_const_none || args[4] != mp_const_none) {
        if (args[3] == mp_const_none || args[4] == mp_const_none) {
            mp_raise_ValueError(MP_ERROR_TEXT(
                "shot statistics cursor requires start and id"));
        }
        request.payload.statistics_page.has_cursor = 1;
        request.payload.statistics_page.cursor_start_utc_us =
            (int64_t)shot_statistics_uint64(args[3]);
        shot_copy_text(request.id, sizeof(request.id), args[4],
                       "cursor_id");
    }
    request.limit = (uint16_t)shot_uint32(args[5], 1,
        COFFEE_SHOT_STATISTICS_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_shot_statistics_page_obj, 6, 6,
    coffee_uart_shot_statistics_page);

static mp_obj_t coffee_uart_shot_review(size_t n_args, const mp_obj_t *args) {
    if (n_args != 1 && n_args != 7 && n_args != 8)
        mp_raise_TypeError(MP_ERROR_TEXT("shot_review expects an id or a full review"));
    coffee_shot_request_t request = {};
    request.kind = n_args == 1 ? COFFEE_SHOT_REQUEST_REVIEW_GET : COFFEE_SHOT_REQUEST_REVIEW_SAVE;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    if (n_args >= 7) {
        request.review.revision = shot_uint32(args[1], 0, INT32_MAX - 1);
        for (size_t i = 0; i < 4; ++i)
            request.review.scores[i] = args[i + 2] == mp_const_none ? -1 :
                (int8_t)shot_uint32(args[i + 2], 0, 10);
        if (!mp_obj_is_str(args[6])) mp_raise_ValueError(MP_ERROR_TEXT("invalid review notes"));
        size_t length;
        const char *notes = mp_obj_str_get_data(args[6], &length);
        if (length >= sizeof(request.review.notes) || memchr(notes, 0, length))
            mp_raise_ValueError(MP_ERROR_TEXT("invalid review notes"));
        memcpy(request.review.notes, notes, length);
        request.review.preserve_modifier = n_args == 7;
        if (n_args == 8 && args[7] != mp_const_none)
            shot_copy_text(request.review.modifier, sizeof(request.review.modifier),
                           args[7], "modifier");
    }
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_shot_review_obj, 1, 8, coffee_uart_shot_review);

static mp_obj_t coffee_uart_shot_detail(mp_obj_t id_object) {
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_SHOT_DETAIL;
    shot_copy_text(request.id, sizeof(request.id), id_object, "id");
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_shot_detail_obj,
                                 coffee_uart_shot_detail);

static mp_obj_t coffee_uart_shot_samples(size_t n_args,
                                         const mp_obj_t *args) {
    if (n_args != 3) {
        mp_raise_TypeError(MP_ERROR_TEXT("shot_samples expects id, offset, and limit"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_SHOT_SAMPLES;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.offset = shot_uint32(args[1], 0, 100000);
    request.limit = (uint16_t)shot_uint32(args[2], 1,
                                          COFFEE_SHOT_SAMPLE_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_shot_samples_obj,
    3, 3, coffee_uart_shot_samples);

static mp_obj_t coffee_uart_shot_scale_events(size_t n_args,
                                              const mp_obj_t *args) {
    if (n_args != 3) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "shot_scale_events expects id, offset, and limit"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_SHOT_SCALE_EVENTS;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.offset = shot_uint32(args[1], 0, 100000);
    request.limit = (uint16_t)shot_uint32(args[2], 1,
        COFFEE_SHOT_SCALE_EVENT_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_shot_scale_events_obj,
    3, 3, coffee_uart_shot_scale_events);

static mp_obj_t coffee_uart_shot_pressure_events(size_t n_args,
                                                 const mp_obj_t *args) {
    if (n_args != 3) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "shot_pressure_events expects id, offset, and limit"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_SHOT_PRESSURE_EVENTS;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.offset = shot_uint32(args[1], 0, 100000);
    request.limit = (uint16_t)shot_uint32(args[2], 1,
        COFFEE_SHOT_PRESSURE_EVENT_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_shot_pressure_events_obj, 3, 3,
    coffee_uart_shot_pressure_events);

static mp_obj_t coffee_uart_recording_samples(size_t n_args,
                                              const mp_obj_t *args) {
    for (size_t i = 3; i < n_args; ++i) {
        if (args[i] != mp_const_true && args[i] != mp_const_false)
            mp_raise_ValueError(MP_ERROR_TEXT("recording flags must be boolean"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECORDING_SAMPLES;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.offset = shot_uint32(args[1], 0, 100000);
    request.recording_columns = n_args >= 5 && args[4] == mp_const_true ? 2 :
        n_args >= 4 && args[3] == mp_const_true;
    request.history_thermal = n_args == 6 && args[5] == mp_const_true;
    if (request.history_thermal && request.recording_columns != 2)
        mp_raise_ValueError(MP_ERROR_TEXT("history window requires thermal samples"));
    request.limit = (uint16_t)shot_uint32(args[2], 1,
        request.recording_columns ? COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX :
                                    COFFEE_SHOT_RECORDING_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_recording_samples_obj,
    3, 6, coffee_uart_recording_samples);

static mp_obj_t coffee_uart_recording_scale_events(size_t n_args,
                                                   const mp_obj_t *args) {
    if (n_args < 3 || n_args > 4) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "recording_scale_events expects id, offset, limit, and optional columns flag"));
    }
    if (n_args == 4 && args[3] != mp_const_true &&
        args[3] != mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("columns flag must be boolean"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECORDING_SCALE_EVENTS;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.offset = shot_uint32(args[1], 0, 100000);
    request.recording_columns = n_args == 4 && args[3] == mp_const_true;
    request.limit = (uint16_t)shot_uint32(args[2], 1,
        request.recording_columns ? COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX :
                                    COFFEE_SHOT_RECORDING_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_recording_scale_events_obj, 3, 4,
    coffee_uart_recording_scale_events);

static mp_obj_t coffee_uart_recording_pressure_events(size_t n_args,
                                                      const mp_obj_t *args) {
    if (n_args < 3 || n_args > 4) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "recording_pressure_events expects id, offset, limit, and optional columns flag"));
    }
    if (n_args == 4 && args[3] != mp_const_true &&
        args[3] != mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("columns flag must be boolean"));
    }
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECORDING_PRESSURE_EVENTS;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.offset = shot_uint32(args[1], 0, 100000);
    request.recording_columns = n_args == 4 && args[3] == mp_const_true;
    request.limit = (uint16_t)shot_uint32(args[2], 1,
        request.recording_columns ? COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX :
                                    COFFEE_SHOT_RECORDING_PAGE_MAX);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_recording_pressure_events_obj, 3, 4,
    coffee_uart_recording_pressure_events);

static mp_obj_t coffee_uart_shot_flow_debug_page(size_t n_args,
                                                 const mp_obj_t *args) {
    if (n_args != 3)
        mp_raise_TypeError(MP_ERROR_TEXT(
            "shot_flow_debug_page expects id, offset, and limit"));
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_FLOW_DEBUG_PAGE;
    shot_copy_text(request.id, sizeof(request.id), args[0], "id");
    request.offset = shot_uint32(args[1], 0, 100000);
    request.limit = (uint16_t)shot_uint32(args[2], 1, 4);
    return mp_obj_new_int_from_uint(submit_shot_request(&request));
}
