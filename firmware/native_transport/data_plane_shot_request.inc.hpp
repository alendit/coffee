

__attribute__((noinline))
void process_shot_request(const coffee_shot_request_t &request) {
    const uint64_t process_started_us = now_us();
    const uint32_t storage_queue_us = request.submitted_at_us == 0 ? 0 :
        static_cast<uint32_t>(process_started_us - request.submitted_at_us);
    if (!s_shot_store_ready || !s_shot_store.ready ||
        s_shot_query_result == nullptr || s_shot_job_json == nullptr) {
        if (request.kind == COFFEE_SHOT_REQUEST_STOP_LEARNING_UPDATE ||
            request.kind == COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET)
            set_stop_learning_error("shot database is unavailable");
        if (request.kind == COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET)
            set_temperature_learning_error("shot database is unavailable");
        set_job(request.job_id, 3, "shot database is unavailable");
        coffee_data_plane_control_owner_wake_ui();
        return;
    }
    const size_t json_capacity =
        request.kind == COFFEE_SHOT_REQUEST_RECORDING_SAMPLES ||
        request.kind == COFFEE_SHOT_REQUEST_RECORDING_SCALE_EVENTS ||
        request.kind == COFFEE_SHOT_REQUEST_RECORDING_PRESSURE_EVENTS ||
        request.kind == COFFEE_SHOT_REQUEST_RECIPE_DETAIL ||
        request.kind == COFFEE_SHOT_REQUEST_SHOT_DETAIL ?
            kShotJobJsonBytes : COFFEE_LOG_PAGE_MAX;
    memset(s_shot_query_result, 0, sizeof(*s_shot_query_result));
    coffee_stop_learning_state_t &stop_learning_result =
        s_shot_query_result->stop_learning;
    coffee_temperature_learning_state_t &temperature_learning_result =
        s_shot_query_result->temperature_learning;
    s_shot_job_json[0] = '\0';
    size_t json_length = 0;
    uint32_t sqlite_us = 0;
    uint32_t c_json_us = 0;
    uint32_t next_offset = request.offset;
    bool eof = true;
    int rc = SQLITE_MISUSE;
    bool stop_learning_request = false;
    bool temperature_learning_request = false;
    bool temperature_learning_reset_request = false;
    switch (request.kind) {
        case COFFEE_SHOT_REQUEST_RECIPE_CREATE:
            rc = coffee_shot_store_recipe_create(&s_shot_store,
                &request.recipe, &s_shot_query_result->recipe);
            if (rc == SQLITE_OK) json_length = coffee_shot_json_recipe(
                &s_shot_query_result->recipe, s_shot_job_json,
                json_capacity);
            break;
        case COFFEE_SHOT_REQUEST_RECIPE_REVISE:
            rc = coffee_shot_store_recipe_revise(&s_shot_store,
                &request.recipe, &s_shot_query_result->recipe);
            if (rc == SQLITE_OK) json_length = coffee_shot_json_recipe(
                &s_shot_query_result->recipe, s_shot_job_json,
                json_capacity);
            break;
        case COFFEE_SHOT_REQUEST_RECIPE_ARCHIVE:
            rc = coffee_shot_store_recipe_archive(&s_shot_store,
                request.id, request.revision);
            if (rc == SQLITE_OK) {
                // Storage owns this preallocated PSRAM result slot serially.
                coffee_shot_recipe_t *selected = &s_shot_query_result->recipe;
                rc = coffee_shot_store_selected_recipe(&s_shot_store, selected);
                if (rc == SQLITE_OK) rc = coffee_shot_store_recipe_program(
                    &s_shot_store, selected, &s_storage_recipe_program);
                if (rc == SQLITE_OK) publish_selected_recipe(*selected, s_storage_recipe_program);
            }
            if (rc == SQLITE_OK) {
                coffee_text_t length_text = coffee_text_begin(s_shot_job_json, json_capacity);
                coffee_text_append(&length_text, "{\"id\":\"");
                coffee_text_append(&length_text, request.id);
                coffee_text_append(&length_text, "\",\"archived\":true}");
                int length = (int)length_text.length;
                json_length = length > 0 ? static_cast<size_t>(length) : 0;
            }
            break;
        case COFFEE_SHOT_REQUEST_RECIPE_SELECT:
            rc = coffee_shot_store_recipe_select_program(&s_shot_store,
                request.id, request.revision, &s_shot_query_result->recipe,
                &s_storage_recipe_program);
            if (rc == SQLITE_OK) {
                publish_selected_recipe(s_shot_query_result->recipe, s_storage_recipe_program);
                json_length = coffee_shot_json_recipe(
                    &s_shot_query_result->recipe, s_shot_job_json,
                    json_capacity);
            }
            break;
        case COFFEE_SHOT_REQUEST_RECIPE_DETAIL:
            rc = coffee_shot_store_recipe_detail(&s_shot_store,
                request.id, request.revision, &s_shot_query_result->recipe);
            if (rc == SQLITE_OK) json_length = coffee_shot_json_recipe(
                &s_shot_query_result->recipe, s_shot_job_json,
                json_capacity);
            if (rc == SQLITE_OK && json_length > 0 &&
                s_shot_query_result->recipe.profile_kind != COFFEE_RECIPE_VICTORIA) {
                const char member[] = ",\"profile\":";
                const size_t prefix = json_length - 1;
                memcpy(s_shot_job_json + prefix, member, sizeof(member) - 1);
                const size_t offset = prefix + sizeof(member) - 1;
                size_t profile_length = 0;
                rc = coffee_shot_store_recipe_profile_text(&s_shot_store,
                    &s_shot_query_result->recipe, s_shot_job_json + offset,
                    json_capacity - offset - 2, &profile_length);
                if (rc == SQLITE_OK) {
                    json_length = offset + profile_length + 1;
                    s_shot_job_json[json_length - 1] = '}';
                    s_shot_job_json[json_length] = '\0';
                }
            }
            break;
        case COFFEE_SHOT_REQUEST_RECIPE_PAGE:
            rc = coffee_shot_store_recipe_library(&s_shot_store,
                request.offset, request.limit, request.include_archived != 0,
                request.exclude_drafts == 0, &s_shot_query_result->recipe_page);
            if (rc == SQLITE_OK) {
                const coffee_shot_recipe_page_t &page =
                    s_shot_query_result->recipe_page;
                uint8_t page_eof = 0;
                json_length = coffee_shot_json_recipe_page_bounded(&page,
                    request.offset, s_shot_job_json, json_capacity,
                    &next_offset, &page_eof);
                eof = page_eof != 0;
            }
            break;
        case COFFEE_SHOT_REQUEST_SHOT_PAGE:
            rc = coffee_shot_store_shot_page(&s_shot_store,
                request.offset, request.limit, &s_shot_query_result->shot_page);
            if (rc == SQLITE_OK) {
                const coffee_shot_page_t &page = s_shot_query_result->shot_page;
                json_length = coffee_shot_json_shot_page(&page,
                    request.offset, s_shot_job_json, json_capacity);
                next_offset = page.next_offset;
                eof = page.eof != 0;
            }
            break;
        case COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE: {
            const uint64_t started = now_us();
            rc = coffee_shot_store_shot_statistics_page(&s_shot_store,
                request.payload.statistics_page.from_utc_us,
                request.payload.statistics_page.to_utc_us,
                request.payload.statistics_page.has_snapshot != 0,
                request.payload.statistics_page.snapshot_rowid,
                request.payload.statistics_page.has_cursor != 0,
                request.payload.statistics_page.cursor_start_utc_us,
                request.payload.statistics_page.has_cursor ?
                    request.id : nullptr,
                request.limit, &s_shot_query_result->shot_statistics_page);
            sqlite_us = static_cast<uint32_t>(now_us() - started);
            if (rc == SQLITE_OK) {
                const coffee_shot_statistics_page_t &page =
                    s_shot_query_result->shot_statistics_page;
                const uint64_t encode_started = now_us();
                json_length = coffee_shot_json_shot_statistics_page(&page,
                    s_shot_job_json, json_capacity);
                c_json_us = static_cast<uint32_t>(now_us() - encode_started);
                eof = page.has_more == 0;
            }
            break;
        }
        case COFFEE_SHOT_REQUEST_REVIEW_GET:
        case COFFEE_SHOT_REQUEST_REVIEW_SAVE:
            rc = coffee_shot_store_review(&s_shot_store, request.id,
                request.kind == COFFEE_SHOT_REQUEST_REVIEW_SAVE ? &request.review : nullptr,
                &s_shot_query_result->review);
            if (rc == SQLITE_OK) json_length = coffee_shot_json_review(
                &s_shot_query_result->review, s_shot_job_json, json_capacity);
            break;
        case COFFEE_SHOT_REQUEST_SHOT_DETAIL:
            {
            const uint64_t started = now_us();
            rc = coffee_shot_store_shot_detail(&s_shot_store, request.id,
                &s_shot_query_result->shot);
            sqlite_us = static_cast<uint32_t>(now_us() - started);
            if (rc == SQLITE_OK) {
                const uint64_t encode_started = now_us();
                json_length = coffee_shot_json_shot_detail(
                    &s_shot_query_result->shot, s_shot_job_json,
                json_capacity);
                c_json_us = static_cast<uint32_t>(now_us() - encode_started);
            }
            break;
            }
        case COFFEE_SHOT_REQUEST_SHOT_SAMPLES:
        case COFFEE_SHOT_REQUEST_RECORDING_SAMPLES: {
            const uint64_t started = now_us();
            if (request.kind == COFFEE_SHOT_REQUEST_RECORDING_SAMPLES &&
                request.recording_columns == 2) {
                rc = coffee_shot_store_recording_sample_page(&s_shot_store,
                    request.id, request.offset, request.limit,
                    &s_shot_query_result->sample_page);
            } else {
                rc = coffee_shot_store_sample_page(&s_shot_store,
                    request.id, request.offset, request.limit,
                    &s_shot_query_result->sample_page);
            }
            sqlite_us = static_cast<uint32_t>(now_us() - started);
            if (rc == SQLITE_OK) {
                const coffee_shot_sample_page_t &page =
                    s_shot_query_result->sample_page;
                uint8_t page_eof = 0;
                const uint64_t encode_started = now_us();
                json_length = request.recording_columns == 2 ?
                    coffee_shot_json_thermal_page_columns_bounded(&page,
                        request.offset, s_shot_job_json, json_capacity,
                        &next_offset, &page_eof) : request.recording_columns ?
                    coffee_shot_json_sample_page_columns_bounded(&page,
                        request.offset, s_shot_job_json, json_capacity,
                        &next_offset, &page_eof) :
                    coffee_shot_json_sample_page_bounded(&page,
                        request.offset, s_shot_job_json, json_capacity,
                        &next_offset, &page_eof);
                c_json_us = static_cast<uint32_t>(now_us() - encode_started);
                eof = page_eof != 0;
            }
            break;
        }
        case COFFEE_SHOT_REQUEST_SHOT_SCALE_EVENTS:
        case COFFEE_SHOT_REQUEST_RECORDING_SCALE_EVENTS: {
            const uint64_t started = now_us();
            rc = coffee_shot_store_scale_event_page(&s_shot_store,
                request.id, request.offset, request.limit,
                &s_shot_query_result->scale_page);
            sqlite_us = static_cast<uint32_t>(now_us() - started);
            if (rc == SQLITE_OK) {
                const coffee_shot_scale_page_t &page =
                    s_shot_query_result->scale_page;
                uint8_t page_eof = 0;
                const uint64_t encode_started = now_us();
                json_length = request.recording_columns ?
                    coffee_shot_json_scale_event_page_columns_bounded(&page,
                        request.offset, s_shot_job_json, json_capacity,
                        &next_offset, &page_eof) :
                    coffee_shot_json_scale_event_page_bounded(&page,
                        request.offset, s_shot_job_json, json_capacity,
                        &next_offset, &page_eof);
                c_json_us = static_cast<uint32_t>(now_us() - encode_started);
                eof = page_eof != 0;
            }
            break;
        }
        case COFFEE_SHOT_REQUEST_SHOT_PRESSURE_EVENTS:
        case COFFEE_SHOT_REQUEST_RECORDING_PRESSURE_EVENTS: {
            const uint64_t started = now_us();
            rc = coffee_shot_store_pressure_event_page(&s_shot_store,
                request.id, request.offset, request.limit,
                &s_shot_query_result->pressure_page);
            sqlite_us = static_cast<uint32_t>(now_us() - started);
            if (rc == SQLITE_OK) {
                const coffee_shot_pressure_page_t &page =
                    s_shot_query_result->pressure_page;
                uint8_t page_eof = 0;
                const uint64_t encode_started = now_us();
                json_length = request.recording_columns ?
                    coffee_shot_json_pressure_event_page_columns_bounded(&page,
                        request.offset, s_shot_job_json, json_capacity,
                        &next_offset, &page_eof) :
                    coffee_shot_json_pressure_event_page_bounded(&page,
                        request.offset, s_shot_job_json, json_capacity,
                        &next_offset, &page_eof);
                c_json_us = static_cast<uint32_t>(now_us() - encode_started);
                eof = page_eof != 0;
            }
            break;
        }
        case COFFEE_SHOT_REQUEST_FLOW_DEBUG_PAGE: {
            const uint64_t started = now_us();
            rc = coffee_shot_store_flow_debug_page(&s_shot_store,
                request.id, request.offset, request.limit,
                &s_shot_query_result->flow_debug_page);
            sqlite_us = static_cast<uint32_t>(now_us() - started);
            if (rc == SQLITE_OK) {
                uint8_t page_eof = 0;
                const uint64_t encode_started = now_us();
                json_length = encode_flow_debug_page(
                    s_shot_query_result->flow_debug_page, request.id,
                    request.offset, s_shot_job_json, json_capacity,
                    &next_offset, &eof);
                c_json_us = static_cast<uint32_t>(now_us() - encode_started);
                if (json_length == 0) rc = SQLITE_TOOBIG;
                (void)page_eof;
            }
            break;
        }
        case COFFEE_SHOT_REQUEST_STOP_LEARNING_UPDATE:
            stop_learning_request = true;
            rc = coffee_shot_store_stop_learning_apply(
                &s_shot_store, &request.stop_learning,
                &stop_learning_result);
            if (rc == SQLITE_OK) {
                coffee_text_t length_text = coffee_text_begin(s_shot_job_json, json_capacity);
                coffee_text_append(&length_text, "{\"state\":\"saved\",\"correction_cg\":");
                coffee_text_signed(&length_text, stop_learning_result.correction_cg);
                coffee_text_append(&length_text, ",\"revision\":");
                coffee_text_unsigned(&length_text, stop_learning_result.revision, 10, 0, 0);
                coffee_text_append(&length_text, "}");
                const int length = (int)length_text.length;
                if (length < 0 ||
                    static_cast<size_t>(length) >= json_capacity) {
                    rc = SQLITE_TOOBIG;
                } else {
                    json_length = static_cast<size_t>(length);
                    set_stop_learning_status(&stop_learning_result, true,
                                             nullptr);
                }
            }
            break;
        case COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET:
            stop_learning_request = true;
            rc = coffee_shot_store_stop_learning_reset(
                &s_shot_store, request.stop_learning.profile_key,
                &stop_learning_result);
            if (rc == SQLITE_OK) {
                coffee_text_t length_text = coffee_text_begin(s_shot_job_json, json_capacity);
                coffee_text_append(&length_text, "{\"state\":\"reset\",\"revision\":");
                coffee_text_unsigned(&length_text, stop_learning_result.revision, 10, 0, 0);
                coffee_text_append(&length_text, "}");
                const int length = (int)length_text.length;
                if (length < 0 ||
                    static_cast<size_t>(length) >= json_capacity) {
                    rc = SQLITE_TOOBIG;
                } else {
                    json_length = static_cast<size_t>(length);
                    set_stop_learning_status(&stop_learning_result, true,
                                             nullptr);
                }
            }
            break;
        case COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET: {
            temperature_learning_request = true;
            temperature_learning_reset_request = true;
            rc = coffee_shot_store_temperature_learning_reset(
                &s_shot_store,
                request.payload.temperature_learning_profile_key,
                &temperature_learning_result);
            if (rc == SQLITE_OK) {
                coffee_text_t length_text = coffee_text_begin(s_shot_job_json, json_capacity);
                coffee_text_append(&length_text, "{\"state\":\"reset\",\"revision\":");
                coffee_text_unsigned(&length_text, temperature_learning_result.revision, 10, 0, 0);
                coffee_text_append(&length_text, "}");
                const int length = (int)length_text.length;
                if (length < 0 || static_cast<size_t>(length) >=
                        json_capacity) {
                    rc = SQLITE_TOOBIG;
                } else {
                    json_length = static_cast<size_t>(length);
                    set_temperature_learning_status(
                        &temperature_learning_result, true, nullptr);
                }
            }
            break;
        }
        default:
            break;
    }
    if (rc != SQLITE_OK) {
        const char *error = s_shot_store.error[0] == '\0' ?
            "shot storage operation failed" : s_shot_store.error;
        if (stop_learning_request) set_stop_learning_error(error);
        if (temperature_learning_request)
            set_temperature_learning_error(error);
        set_job(request.job_id, 3, error);
        coffee_data_plane_control_owner_wake_ui();
        if (!s_shot_store.ready) {
            s_shot_store_ready = false;
            set_shot_store_health(2, error);
            s_shot_store_retry_at_us = now_us() + 5000000ULL;
        }
        return;
    }
    if (stop_learning_request)
        finish_stop_learning_request(nullptr, false, nullptr);
    if (temperature_learning_request)
        finish_temperature_learning_request(nullptr, false,
            temperature_learning_reset_request, nullptr);
    complete_json_job(request.job_id, s_shot_job_json, json_length,
                      next_offset, eof, storage_queue_us, sqlite_us,
                      c_json_us, json_capacity);
    coffee_data_plane_control_owner_wake_ui();
}
