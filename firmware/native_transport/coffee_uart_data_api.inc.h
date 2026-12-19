static void dict_store_dynamic_key(mp_obj_t dict, const char *key, mp_obj_t value) {
    mp_obj_dict_store(dict, mp_obj_new_str(key, strlen(key)), value);
}

static const char *data_job_state_name(uint8_t state) {
    switch (state) {
        case 1: return "queued";
        case 2: return "completed";
        case 3: return "failed";
        default: return "unknown";
    }
}

static mp_obj_t coffee_uart_data_start(size_t n_args, const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "data_start expects runtime id and profile revision"));
    }
    char runtime_id[65] = {0};
    char profile_revision[65] = {0};
    copy_text_arg(runtime_id, sizeof(runtime_id), args[0], false);
    copy_text_arg(profile_revision, sizeof(profile_revision), args[1], true);
    const machine_attach_result_t result = coffee_machine_attach(runtime_id, profile_revision);
    // Emit the optional worker diagnostic only after attachment and
    // startup resource cleanup have returned to the calling VM.
    if (result == MACHINE_ATTACHED_BREW_CREATE_FAILED) {
        ESP_LOGE("coffee_brew", "native brew task creation failed");
    }
    if (result == MACHINE_BOOT_FAILED) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("native UART boot failed, check hardware.json and reboot"));
    }
    if (result == MACHINE_PROFILE_MISMATCH) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native UART boot profile or runtime mismatch"));
    }
    if (result == MACHINE_START_FAILED) {
        coffee_uart_raise_data_plane_start_error();
    }
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_data_start_obj, 2, 2,
                                           coffee_uart_data_start);

static mp_obj_t coffee_uart_startup_confirmed(void) {
    coffee_data_plane_startup_confirmed();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_startup_confirmed_obj,
                                 coffee_uart_startup_confirmed);

static void coffee_uart_store_cleaning_flush_status(
        mp_obj_t result, const coffee_machine_snapshot_t *snapshot) {
    dict_store(result, MP_QSTR_cleaning_flush_count,
        mp_obj_new_int_from_uint(snapshot->cleaning_flush_count));
    dict_store(result, MP_QSTR_cleaning_flush_count_uncertain,
        mp_obj_new_bool(snapshot->cleaning_flush_count_uncertain != 0));
}

static mp_obj_t coffee_uart_snapshot(void) {
    coffee_machine_snapshot_t snapshot = {0};
    if (!coffee_data_plane_snapshot(&snapshot)) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native machine snapshot is unavailable"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    bool fresh = snapshot.sample_age_ms <= 5000;
    dict_store(result, MP_QSTR_temperature_c, fresh ?
        mp_obj_new_float(snapshot.temperature_c) : mp_const_none);
    dict_store(result, MP_QSTR_sensor_temperature_c, fresh ?
        mp_obj_new_float(snapshot.sensor_temperature_c) : mp_const_none);
    dict_store(result, MP_QSTR_display_offset_c,
        mp_obj_new_float(snapshot.display_offset_c));
    dict_store(result, MP_QSTR_target_temperature_c,
        mp_obj_new_float(snapshot.target_temperature_c));
    dict_store(result, MP_QSTR_steam_target_temperature_c,
        mp_obj_new_float(snapshot.steam_target_temperature_c));
    dict_store(result, MP_QSTR_effective_target_temperature_c,
        mp_obj_new_float(snapshot.effective_target_temperature_c));
    dict_store(result, MP_QSTR_steam_mode,
        mp_obj_new_bool(snapshot.steam_mode));
    dict_store(result, MP_QSTR_steam_mode_known,
        mp_obj_new_bool(snapshot.steam_mode_known));
    const char *steam_mode_source =
        snapshot.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE ?
            "inferred_gicar_0x10_toggle" :
        snapshot.steam_mode_source ==
            COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT ?
            "inferred_lcc_control_b_0x10_pump_exit" :
        snapshot.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW ?
            "assumed_brew_baseline" : "unknown";
    dict_store(result, MP_QSTR_steam_mode_source,
        mp_obj_new_str(steam_mode_source, strlen(steam_mode_source)));
    dict_store(result, MP_QSTR_sample_age_ms,
        mp_obj_new_int_from_uint(snapshot.sample_age_ms));
    dict_store(result, MP_QSTR_sequence, mp_obj_new_int_from_uint(snapshot.sequence));
    dict_store(result, MP_QSTR_shot_history_revision,
        mp_obj_new_int_from_uint(snapshot.shot_history_revision));
    dict_store(result, MP_QSTR_monotonic_us,
        mp_obj_new_int_from_ull(snapshot.monotonic_us));
    dict_store(result, MP_QSTR_lcc_bytes, mp_obj_new_int_from_uint(snapshot.lcc_bytes));
    dict_store(result, MP_QSTR_gicar_bytes, mp_obj_new_int_from_uint(snapshot.gicar_bytes));
    dict_store(result, MP_QSTR_heater_percent, snapshot.heater_percent < 0 ?
        mp_const_none : mp_obj_new_int(snapshot.heater_percent));
    dict_store(result, MP_QSTR_heater_samples, mp_obj_new_int(snapshot.heater_samples));
    const char *timer_state =
        snapshot.timer_state == COFFEE_MACHINE_TIMER_WARMING ? "warming" :
        snapshot.timer_state == COFFEE_MACHINE_TIMER_COOLING ? "cooling" :
        snapshot.timer_state == COFFEE_MACHINE_TIMER_READY ? "ready" :
        snapshot.timer_state == COFFEE_MACHINE_TIMER_SHOT ? "shot" :
        snapshot.timer_state == COFFEE_MACHINE_TIMER_LAST_SHOT ? "last-shot" :
        snapshot.timer_state == COFFEE_MACHINE_TIMER_CLEANING ? "cleaning" :
        "off";
    dict_store(result, MP_QSTR_timer_state,
        mp_obj_new_str(timer_state, strlen(timer_state)));
    coffee_uart_store_cleaning_flush_status(result, &snapshot);
    dict_store(result, MP_QSTR_display_rotation,
        mp_obj_new_int(snapshot.display_rotation));
    dict_store(result, MP_QSTR_display_rotation_requested,
        mp_obj_new_int(snapshot.display_rotation_requested));
    dict_store(result, MP_QSTR_display_width,
        mp_obj_new_int(snapshot.display_width));
    dict_store(result, MP_QSTR_display_height,
        mp_obj_new_int(snapshot.display_height));
    dict_store(result, MP_QSTR_display_geometry_generation,
        mp_obj_new_int_from_uint(snapshot.display_geometry_generation));
    dict_store(result, MP_QSTR_display_rotation_pending,
        mp_obj_new_bool(snapshot.display_rotation_pending != 0));
    dict_store(result, MP_QSTR_display_rotation_error,
        mp_obj_new_int(snapshot.display_rotation_error));
    char elapsed[16];
    const char *timer_text = coffee_machine_temperature_label(snapshot.timer_state);
    if (snapshot.timer_state == COFFEE_MACHINE_TIMER_SHOT ||
        snapshot.timer_state == COFFEE_MACHINE_TIMER_LAST_SHOT) {
        coffee_text_timer(elapsed, sizeof(elapsed), snapshot.timer_seconds, false);
        timer_text = elapsed;
    } else if (snapshot.timer_state == COFFEE_MACHINE_TIMER_CLEANING) {
        timer_text = "CLEANING";
    }
    dict_store(result, MP_QSTR_timer_text, mp_obj_new_str(timer_text, strlen(timer_text)));
    dict_store(result, MP_QSTR_graph_epoch,
        mp_obj_new_int_from_uint(snapshot.graph_epoch));
    dict_store(result, MP_QSTR_graph_sequence,
        mp_obj_new_int_from_ull(snapshot.graph_sequence));
    dict_store(result, MP_QSTR_graph_head_us,
        mp_obj_new_int_from_ull(snapshot.graph_head_us));
    mp_obj_t graph = mp_obj_new_list(0, NULL);
    for (uint8_t i = 0; i < snapshot.graph_count; ++i) {
        mp_obj_list_append(graph,
            snapshot.graph_tenths[i] == INT16_MIN ? mp_const_none :
            mp_obj_new_float((float)snapshot.graph_tenths[i] / 10.0f));
    }
    dict_store(result, MP_QSTR_temperature_graph_60s, graph);
    mp_obj_t graph_times = mp_obj_new_list(0, NULL);
    for (uint8_t i = 0; i < snapshot.graph_count; ++i) {
        mp_obj_list_append(graph_times,
            mp_obj_new_int_from_ull(snapshot.graph_timestamps_us[i]));
    }
    dict_store(result, MP_QSTR_temperature_graph_times_us, graph_times);
    mp_obj_t heater_graph = mp_obj_new_list(0, NULL);
    for (uint8_t i = 0; i < snapshot.graph_count; ++i) {
        mp_obj_list_append(heater_graph,
            snapshot.heater_graph_percent[i] == INT16_MIN ? mp_const_none :
            mp_obj_new_int(snapshot.heater_graph_percent[i]));
    }
    dict_store(result, MP_QSTR_heater_graph_60s, heater_graph);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_snapshot_obj, coffee_uart_snapshot);

static bool coffee_uart_copy_current_stop_input(
    coffee_stop_input_snapshot_t *snapshot) {
    if (snapshot == NULL) return false;
    uint32_t run_generation;
    state_lock();
    const bool active = coffee_uart.start_committed &&
        !coffee_uart.stop_requested && coffee_uart.async_fault == 0;
    run_generation = coffee_uart.run_generation;
    state_unlock();
    if (!active ||
        !coffee_data_plane_stop_input_snapshot(run_generation, snapshot))
        return false;
    state_lock();
    const bool same_run = coffee_uart.start_committed &&
        !coffee_uart.stop_requested && coffee_uart.async_fault == 0 &&
        coffee_uart.run_generation == run_generation;
    state_unlock();
    return same_run;
}

static mp_obj_t coffee_uart_stop_input_snapshot(void) {
    coffee_stop_input_snapshot_t snapshot = {0};
    if (!coffee_uart_copy_current_stop_input(&snapshot)) return mp_const_none;

    mp_obj_t result = mp_obj_new_dict(0);
    if (!snapshot.ready) {
        dict_store_dynamic_key(result, "ready", mp_const_false);
        dict_store_dynamic_key(result, "run_generation",
            mp_obj_new_int_from_uint(snapshot.run_generation));
        dict_store_dynamic_key(result, "lifecycle_epoch",
            mp_obj_new_int_from_uint(snapshot.lifecycle_epoch));
        dict_store_dynamic_key(result, "publication_generation",
            mp_obj_new_int_from_uint(snapshot.publication_generation));
        dict_store_dynamic_key(result, "telemetry_gap_generation",
            mp_obj_new_int_from_uint(snapshot.telemetry_gap_generation));
        dict_store_dynamic_key(result, "admission_us",
            mp_obj_new_int_from_ull(snapshot.admission_us));
        dict_store_dynamic_key(result, "read_us",
            mp_obj_new_int_from_ull(snapshot.read_us));
        return result;
    }
#define STOP_INPUT_UINT(name, value) \
    dict_store_dynamic_key(result, name, mp_obj_new_int_from_uint(value))
#define STOP_INPUT_US(name, value) \
    dict_store_dynamic_key(result, name, mp_obj_new_int_from_ull(value))
#define STOP_INPUT_BOOL(name, value) \
    dict_store_dynamic_key(result, name, mp_obj_new_bool(value))
    STOP_INPUT_UINT("run_generation", snapshot.run_generation);
    STOP_INPUT_UINT("lifecycle_epoch", snapshot.lifecycle_epoch);
    STOP_INPUT_UINT("publication_generation", snapshot.publication_generation);
    STOP_INPUT_UINT("telemetry_gap_generation",
                    snapshot.telemetry_gap_generation);
    STOP_INPUT_US("admission_us", snapshot.admission_us);
    STOP_INPUT_US("read_us", snapshot.read_us);
    STOP_INPUT_BOOL("ready", snapshot.ready);
    STOP_INPUT_BOOL("gicar_known", snapshot.brew_input.gicar_known);
    STOP_INPUT_BOOL("steam_mode_known",
                    snapshot.brew_input.steam_mode_known != 0);
    STOP_INPUT_BOOL("steam_mode", snapshot.brew_input.steam_mode != 0);
    STOP_INPUT_BOOL("lcc_known", snapshot.brew_input.lcc_known);
    STOP_INPUT_BOOL("timer_known", snapshot.brew_input.timer_known);
    STOP_INPUT_UINT("timer_state", snapshot.brew_input.timer_state);
    dict_store_dynamic_key(result, "cleaning_shot_id",
        mp_obj_new_str(snapshot.brew_input.cleaning_shot_id,
                       strlen(snapshot.brew_input.cleaning_shot_id)));
    STOP_INPUT_BOOL("brew_button", snapshot.brew_input.brew_button);
    STOP_INPUT_US("brew_button_rx_us", snapshot.brew_input.brew_button_rx_us);
    STOP_INPUT_US("brew_rise_rx_us", snapshot.brew_input.brew_rise_rx_us);
    STOP_INPUT_BOOL("steam_button", snapshot.brew_input.steam_button != 0);
    STOP_INPUT_US("steam_button_rx_us",
                  snapshot.brew_input.steam_button_rx_us);
    STOP_INPUT_BOOL("hot_water_button",
                    snapshot.brew_input.hot_water_button != 0);
    STOP_INPUT_US("hot_water_button_rx_us",
                  snapshot.brew_input.hot_water_button_rx_us);
    STOP_INPUT_US("last_gicar_rx_us", snapshot.brew_input.last_gicar_rx_us);
    STOP_INPUT_US("last_lcc_rx_us", snapshot.brew_input.last_lcc_rx_us);
    STOP_INPUT_UINT("shot_phase", snapshot.shot_live.phase);
    dict_store_dynamic_key(result, "shot_id",
        mp_obj_new_str(snapshot.shot_live.shot_id,
                       strlen(snapshot.shot_live.shot_id)));
    STOP_INPUT_US("shot_start_us", snapshot.shot_live.start_monotonic_us);
    STOP_INPUT_BOOL("shot_scale_eligible",
                    snapshot.shot_live.scale_eligible);
    STOP_INPUT_BOOL("shot_has_delta",
                    snapshot.shot_live.has_last_weight_delta);
    dict_store_dynamic_key(result, "shot_delta_cg",
        mp_obj_new_int(snapshot.shot_live.last_weight_delta_cg));
    dict_store_dynamic_key(result, "shot_reported_flow_cg_s",
        mp_obj_new_int(snapshot.shot_reported_flow_cg_s));
    STOP_INPUT_UINT("shot_scale_quality_flags",
                    snapshot.shot_live.scale_quality_flags);
    STOP_INPUT_UINT("shot_completed_sequence",
                    snapshot.shot_live.completed.sequence);
    STOP_INPUT_US("shot_recipe_identity_hash",
                  snapshot.shot_live.recipe_identity_hash);
    STOP_INPUT_UINT("shot_recipe_revision",
                    snapshot.shot_live.recipe_revision);
    STOP_INPUT_BOOL("target_valid", snapshot.target_valid);
    STOP_INPUT_BOOL("profile_yield_requested", snapshot.profile_yield_requested);
    dict_store_dynamic_key(result, "target_output_g",
        mp_obj_new_float(snapshot.target_output_g));
    STOP_INPUT_BOOL("scale_sample_valid", snapshot.scale_sample_valid);
    STOP_INPUT_UINT("scale_address_type", snapshot.scale_address_type);
    dict_store_dynamic_key(result, "scale_address",
        mp_obj_new_bytes(snapshot.scale_address,
                         sizeof(snapshot.scale_address)));
    STOP_INPUT_UINT("scale_generation", snapshot.scale_generation);
    STOP_INPUT_UINT("scale_sequence", snapshot.scale_sequence);
    STOP_INPUT_US("scale_received_us", snapshot.scale_received_us);
    if (snapshot.scale_sample_valid)
        STOP_INPUT_US("scale_published_us", snapshot.scale_published_us);
#undef STOP_INPUT_BOOL
#undef STOP_INPUT_US
#undef STOP_INPUT_UINT
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_stop_input_snapshot_obj,
                                 coffee_uart_stop_input_snapshot);

static coffee_builtin_frame_id_t coffee_uart_protocol_frame_id(
    mp_obj_t name_object) {
    if (!mp_obj_is_str(name_object)) {
        mp_raise_TypeError(MP_ERROR_TEXT("frame name must be a string"));
    }
    size_t name_length = 0;
    const char *name = mp_obj_str_get_data(name_object, &name_length);
    coffee_builtin_frame_id_t id =
        coffee_builtin_frame_id_for_name(name, name_length);
    if (id == COFFEE_BUILTIN_FRAME_ID_COUNT) {
        mp_raise_ValueError(MP_ERROR_TEXT("unknown built-in frame"));
    }
    return id;
}

static coffee_builtin_signal_id_t coffee_uart_protocol_signal_id(
    mp_obj_t name_object) {
    if (!mp_obj_is_str(name_object)) {
        mp_raise_TypeError(MP_ERROR_TEXT("signal name must be a string"));
    }
    size_t name_length = 0;
    const char *name = mp_obj_str_get_data(name_object, &name_length);
    coffee_builtin_signal_id_t id =
        coffee_builtin_signal_id_for_name(name, name_length);
    if (id == COFFEE_BUILTIN_SIGNAL_ID_COUNT) {
        mp_raise_ValueError(MP_ERROR_TEXT("unknown built-in signal"));
    }
    return id;
}

static mp_obj_t coffee_uart_protocol_validate_frame(mp_obj_t name_object,
                                                     mp_obj_t frame_object) {
    coffee_builtin_frame_id_t id =
        coffee_uart_protocol_frame_id(name_object);
    mp_buffer_info_t frame;
    mp_get_buffer_raise(frame_object, &frame, MP_BUFFER_READ);
    return mp_obj_new_bool(coffee_builtin_frame_validate(
        id, frame.buf, frame.len));
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_protocol_validate_frame_obj,
                                 coffee_uart_protocol_validate_frame);

static mp_obj_t coffee_uart_protocol_decode_frame(mp_obj_t name_object,
                                                   mp_obj_t frame_object) {
    coffee_builtin_frame_id_t frame_id =
        coffee_uart_protocol_frame_id(name_object);
    mp_buffer_info_t frame;
    mp_get_buffer_raise(frame_object, &frame, MP_BUFFER_READ);
    int32_t values[COFFEE_BUILTIN_SIGNAL_COUNT] = {0};
    int32_t sensor_adc = -1;
    uint32_t signal_mask = 0;
    if (!coffee_builtin_frame_decode_with_sensor_adc(
            frame_id, frame.buf, frame.len, values, &signal_mask,
            &sensor_adc)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "frame does not match the built-in protocol"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    for (unsigned i = 0; i < COFFEE_BUILTIN_SIGNAL_COUNT; ++i) {
        if ((signal_mask & ((uint32_t)1U << i)) == 0) continue;
        const coffee_builtin_signal_descriptor_t *signal =
            coffee_builtin_signal_descriptor((coffee_builtin_signal_id_t)i);
        mp_obj_t value = signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN ?
            mp_obj_new_bool(values[i] != 0) : mp_obj_new_int(values[i]);
        dict_store_dynamic_key(result, signal->name, value);
    }
    if (frame_id == COFFEE_BUILTIN_FRAME_GICAR_REPLY) {
        dict_store(result, MP_QSTR__sensor_adc, sensor_adc >= 0 ?
            mp_obj_new_int(sensor_adc) : mp_const_none);
    }
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_protocol_decode_frame_obj,
                                 coffee_uart_protocol_decode_frame);

static mp_obj_t coffee_uart_protocol_decode_signal(mp_obj_t name_object,
                                                    mp_obj_t frame_object) {
    coffee_builtin_signal_id_t id =
        coffee_uart_protocol_signal_id(name_object);
    mp_buffer_info_t frame;
    mp_get_buffer_raise(frame_object, &frame, MP_BUFFER_READ);
    int32_t value = 0;
    if (!coffee_builtin_signal_decode(id, frame.buf, frame.len, &value)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "frame does not match the signal protocol"));
    }
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(id);
    return signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN ?
        mp_obj_new_bool(value != 0) : mp_obj_new_int(value);
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_protocol_decode_signal_obj,
                                 coffee_uart_protocol_decode_signal);

static mp_obj_t coffee_uart_protocol_encode_signal(mp_obj_t name_object,
                                                    mp_obj_t value_object) {
    coffee_builtin_signal_id_t id =
        coffee_uart_protocol_signal_id(name_object);
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(id);
    int32_t value = 0;
    if (signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN) {
        if (value_object != mp_const_true && value_object != mp_const_false) {
            mp_raise_TypeError(MP_ERROR_TEXT("boolean signal needs bool"));
        }
        value = value_object == mp_const_true;
    } else {
        if (value_object == mp_const_true || value_object == mp_const_false) {
            mp_raise_TypeError(MP_ERROR_TEXT("numeric signal needs int"));
        }
        mp_int_t integer = mp_obj_get_int(value_object);
        if (integer < INT32_MIN || integer > INT32_MAX) {
            mp_raise_ValueError(MP_ERROR_TEXT("signal value is out of range"));
        }
        value = (int32_t)integer;
    }
    uint8_t offset = 0, mask = 0, encoded = 0;
    if (!coffee_builtin_signal_encode(id, value, &offset, &mask, &encoded)) {
        mp_raise_ValueError(MP_ERROR_TEXT("signal value is out of range"));
    }
    mp_obj_t items[3] = {mp_obj_new_int(offset), mp_obj_new_int(mask),
                         mp_obj_new_int(encoded)};
    return mp_obj_new_tuple(3, items);
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_protocol_encode_signal_obj,
                                 coffee_uart_protocol_encode_signal);

static mp_obj_t coffee_uart_protocol_repair_frame(mp_obj_t name_object,
                                                   mp_obj_t frame_object) {
    coffee_builtin_frame_id_t id =
        coffee_uart_protocol_frame_id(name_object);
    mp_buffer_info_t frame;
    mp_get_buffer_raise(frame_object, &frame, MP_BUFFER_READ);
    uint8_t result[COFFEE_BUILTIN_MAX_FRAME_BYTES] = {0};
    const coffee_builtin_frame_descriptor_t *descriptor =
        coffee_builtin_frame_descriptor(id);
    if (frame.len != descriptor->length || frame.len > sizeof(result)) {
        mp_raise_ValueError(MP_ERROR_TEXT("frame length does not match"));
    }
    memcpy(result, frame.buf, frame.len);
    if (!coffee_builtin_frame_repair(id, result, frame.len)) {
        mp_raise_ValueError(MP_ERROR_TEXT("frame checksum repair failed"));
    }
    return mp_obj_new_bytes(result, frame.len);
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_protocol_repair_frame_obj,
                                 coffee_uart_protocol_repair_frame);

static mp_obj_t coffee_uart_protocol_make_frame(mp_obj_t name_object,
                                                 mp_obj_t payload_object) {
    coffee_builtin_frame_id_t id =
        coffee_uart_protocol_frame_id(name_object);
    mp_buffer_info_t payload;
    mp_get_buffer_raise(payload_object, &payload, MP_BUFFER_READ);
    uint8_t frame[COFFEE_BUILTIN_MAX_FRAME_BYTES] = {0};
    if (!coffee_builtin_frame_make(id, payload.buf, payload.len, frame)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "payload does not match the built-in frame"));
    }
    const coffee_builtin_frame_descriptor_t *descriptor =
        coffee_builtin_frame_descriptor(id);
    return mp_obj_new_bytes(frame, descriptor->length);
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_protocol_make_frame_obj,
                                 coffee_uart_protocol_make_frame);

static const char *coffee_machine_event_direction_name(uint8_t direction) {
    return direction == COFFEE_DIR_LCC_TO_GICAR ? "lcc_to_gicar" :
        direction == COFFEE_DIR_GICAR_TO_LCC ? "gicar_to_lcc" : "unknown";
}

static const char *coffee_machine_event_kind_name(uint8_t kind) {
    return kind == COFFEE_MACHINE_EVENT_GAP ? "gap" : "frame";
}

static mp_obj_t coffee_machine_event_source_object(
    const coffee_machine_event_t *event) {
    const size_t original_length = event->length <= COFFEE_TRANSPORT_CHUNK_BYTES ?
        event->length : COFFEE_TRANSPORT_CHUNK_BYTES;
    const size_t output_length =
        event->output_length <= COFFEE_TRANSPORT_CHUNK_BYTES ?
        event->output_length : COFFEE_TRANSPORT_CHUNK_BYTES;
    mp_obj_t item = mp_obj_new_dict(0);
    dict_store(item, MP_QSTR_sequence,
        mp_obj_new_int_from_uint(event->sequence));
    dict_store(item, MP_QSTR_kind, mp_obj_new_str(
        coffee_machine_event_kind_name(event->kind),
        strlen(coffee_machine_event_kind_name(event->kind))));
    dict_store(item, MP_QSTR_frame_id,
        mp_obj_new_int_from_uint(event->frame_id));
    const char *direction = coffee_machine_event_direction_name(
        event->direction);
    dict_store(item, MP_QSTR_direction,
        mp_obj_new_str(direction, strlen(direction)));
    dict_store(item, MP_QSTR_action, mp_obj_new_str(
        control_action_name(event->action),
        strlen(control_action_name(event->action))));
    dict_store(item, MP_QSTR_capture_flags,
        mp_obj_new_int(event->capture_flags));
    dict_store(item, MP_QSTR_lost, mp_obj_new_int_from_uint(event->lost));
    dict_store(item, MP_QSTR_rx_us,
        (event->timing_flags & COFFEE_TIMING_RX) != 0 ?
        mp_obj_new_int_from_ull(event->rx_us) : mp_const_none);
    dict_store(item, MP_QSTR_tx_fifo_enqueued_us,
        (event->timing_flags & COFFEE_TIMING_TX_ENQUEUE) != 0 ?
        mp_obj_new_int_from_ull(event->tx_fifo_enqueued_us) : mp_const_none);
    dict_store(item, MP_QSTR_frame_ready_us,
        (event->timing_flags & COFFEE_TIMING_FRAME_READY) != 0 ?
        mp_obj_new_int_from_ull(event->frame_ready_us) : mp_const_none);
    dict_store(item, MP_QSTR_rule_processed_us,
        (event->timing_flags & COFFEE_TIMING_RULE_PROCESSED) != 0 ?
        mp_obj_new_int_from_ull(event->rule_processed_us) : mp_const_none);
    dict_store(item, MP_QSTR_tx_lock_wait_us,
        (event->timing_flags & COFFEE_TIMING_TX_LOCK_WAIT) != 0 ?
        mp_obj_new_int_from_ull(event->tx_lock_wait_us) : mp_const_none);
    dict_store(item, MP_QSTR_tx_fifo_enqueued,
        (event->timing_flags & COFFEE_TIMING_TX_ENQUEUE) != 0 ?
        mp_obj_new_int(event->tx_fifo_enqueued) : mp_const_none);
    dict_store(item, MP_QSTR_timing_valid,
        mp_obj_new_int(event->timing_flags));
    dict_store(item, MP_QSTR_original,
        mp_obj_new_bytes(event->original, original_length));
    dict_store(item, MP_QSTR_output,
        mp_obj_new_bytes(event->output, output_length));
    mp_obj_t owner_ids = mp_obj_new_list(0, NULL);
    const uint8_t owner_count = event->owner_count <=
        COFFEE_CAPTURE_OWNER_CAPACITY ? event->owner_count :
        COFFEE_CAPTURE_OWNER_CAPACITY;
    for (uint8_t owner = 0; owner < owner_count; owner++) {
        mp_obj_list_append(owner_ids,
            mp_obj_new_int_from_uint(event->owner_ids[owner]));
    }
    dict_store(item, MP_QSTR_owner_ids, owner_ids);
    return item;
}

typedef struct {
    const coffee_machine_event_t *cached_source;
    mp_obj_t original_bytes;
    mp_obj_t output_bytes;
} coffee_machine_subscription_emit_context_t;

static void coffee_machine_subscription_select_source(
    coffee_machine_subscription_emit_context_t *context,
    const coffee_machine_event_t *source) {
    if (context->cached_source != source) {
        context->cached_source = source;
        context->original_bytes = MP_OBJ_NULL;
        context->output_bytes = MP_OBJ_NULL;
    }
}

static mp_obj_t coffee_machine_subscription_source_bytes(
    coffee_machine_subscription_emit_context_t *context,
    const coffee_machine_event_t *source, bool output) {
    coffee_machine_subscription_select_source(context, source);
    mp_obj_t *cached = output ? &context->output_bytes :
        &context->original_bytes;
    if (*cached == MP_OBJ_NULL) {
        const uint8_t *data = output ? source->output : source->original;
        size_t length = output ? source->output_length : source->length;
        if (length > COFFEE_TRANSPORT_CHUNK_BYTES) {
            length = COFFEE_TRANSPORT_CHUNK_BYTES;
        }
        *cached = mp_obj_new_bytes(data, length);
    }
    return *cached;
}

static void coffee_machine_subscription_store_source_fields(
    mp_obj_t item, const coffee_machine_event_t *event,
    coffee_machine_subscription_emit_context_t *context) {
    const char *kind = coffee_machine_event_kind_name(event->kind);
    const char *direction = coffee_machine_event_direction_name(
        event->direction);
    const char *action = control_action_name(event->action);
    const uint8_t owner_count = event->owner_count <=
        COFFEE_CAPTURE_OWNER_CAPACITY ? event->owner_count :
        COFFEE_CAPTURE_OWNER_CAPACITY;
    dict_store(item, MP_QSTR_sequence,
        mp_obj_new_int_from_uint(event->sequence));
    dict_store(item, MP_QSTR_kind,
        mp_obj_new_str(kind, strlen(kind)));
    dict_store(item, MP_QSTR_frame_id,
        mp_obj_new_int_from_uint(event->frame_id));
    dict_store(item, MP_QSTR_direction,
        mp_obj_new_str(direction, strlen(direction)));
    dict_store(item, MP_QSTR_action,
        mp_obj_new_str(action, strlen(action)));
    dict_store(item, MP_QSTR_capture_flags,
        mp_obj_new_int(event->capture_flags));
    dict_store(item, MP_QSTR_lost,
        mp_obj_new_int_from_uint(event->lost));
    dict_store(item, MP_QSTR_rx_us,
        (event->timing_flags & COFFEE_TIMING_RX) != 0 ?
        mp_obj_new_int_from_ull(event->rx_us) : mp_const_none);
    dict_store(item, MP_QSTR_tx_fifo_enqueued_us,
        (event->timing_flags & COFFEE_TIMING_TX_ENQUEUE) != 0 ?
        mp_obj_new_int_from_ull(event->tx_fifo_enqueued_us) : mp_const_none);
    dict_store(item, MP_QSTR_frame_ready_us,
        (event->timing_flags & COFFEE_TIMING_FRAME_READY) != 0 ?
        mp_obj_new_int_from_ull(event->frame_ready_us) : mp_const_none);
    dict_store(item, MP_QSTR_rule_processed_us,
        (event->timing_flags & COFFEE_TIMING_RULE_PROCESSED) != 0 ?
        mp_obj_new_int_from_ull(event->rule_processed_us) : mp_const_none);
    dict_store(item, MP_QSTR_tx_lock_wait_us,
        (event->timing_flags & COFFEE_TIMING_TX_LOCK_WAIT) != 0 ?
        mp_obj_new_int_from_ull(event->tx_lock_wait_us) : mp_const_none);
    dict_store(item, MP_QSTR_tx_fifo_enqueued,
        (event->timing_flags & COFFEE_TIMING_TX_ENQUEUE) != 0 ?
        mp_obj_new_int(event->tx_fifo_enqueued) : mp_const_none);
    dict_store(item, MP_QSTR_timing_valid,
        mp_obj_new_int(event->timing_flags));
    dict_store(item, MP_QSTR_original,
        coffee_machine_subscription_source_bytes(context, event, false));
    dict_store(item, MP_QSTR_output,
        coffee_machine_subscription_source_bytes(context, event, true));
    mp_obj_t owner_ids = mp_obj_new_list(0, NULL);
    for (uint8_t owner = 0; owner < owner_count; owner++) {
        mp_obj_list_append(owner_ids,
            mp_obj_new_int_from_uint(event->owner_ids[owner]));
    }
    dict_store(item, MP_QSTR_owner_ids, owner_ids);
}

static mp_obj_t coffee_machine_subscription_frame_bytes(
    coffee_machine_subscription_emit_context_t *context,
    const coffee_machine_subscription_event_t *event) {
    const coffee_machine_event_t *source = event->source;
    size_t original_length = source->length <= COFFEE_TRANSPORT_CHUNK_BYTES ?
        source->length : COFFEE_TRANSPORT_CHUNK_BYTES;
    size_t output_length = source->output_length <=
        COFFEE_TRANSPORT_CHUNK_BYTES ? source->output_length :
        COFFEE_TRANSPORT_CHUNK_BYTES;
    if (event->view == COFFEE_MACHINE_VIEW_ORIGINAL &&
        event->frame == source->original &&
        event->frame_length == original_length) {
        return coffee_machine_subscription_source_bytes(
            context, source, false);
    }
    if (event->view == COFFEE_MACHINE_VIEW_OUTPUT &&
        event->frame == source->output &&
        event->frame_length == output_length) {
        return coffee_machine_subscription_source_bytes(
            context, source, true);
    }
    return mp_obj_new_bytes(event->frame, event->frame_length);
}

static mp_obj_t coffee_machine_subscription_event_object(
    const coffee_machine_subscription_event_t *event,
    coffee_machine_subscription_emit_context_t *context) {
    static const char *view_names[] = {"original", "output"};
    static const char *event_names[] = {
        "source", "gap", "frame", "signal", "change", "rising", "falling",
    };
    if (event->kind == COFFEE_SUBSCRIPTION_EVENT_SYNTHETIC_GAP) {
        mp_obj_t item = mp_obj_new_dict(3);
        dict_store(item, MP_QSTR_kind, mp_obj_new_str("gap", 3));
        dict_store(item, MP_QSTR_lost,
            mp_obj_new_int_from_uint(event->lost));
        dict_store(item, MP_QSTR_after_sequence,
            mp_obj_new_int_from_uint(event->after_sequence));
        return item;
    }
    if (event->kind == COFFEE_SUBSCRIPTION_EVENT_SOURCE) {
        mp_obj_t item = mp_obj_new_dict(17);
        coffee_machine_subscription_store_source_fields(item, event->source,
                                                         context);
        return item;
    }
    if (event->kind == COFFEE_SUBSCRIPTION_EVENT_FRAME) {
        mp_obj_t item = mp_obj_new_dict(19 +
            (event->has_sensor_adc ? 1 : 0));
        coffee_machine_subscription_store_source_fields(item, event->source,
                                                         context);
        dict_store(item, MP_QSTR_view,
            mp_obj_new_str(view_names[event->view],
                           strlen(view_names[event->view])));
        dict_store(item, MP_QSTR_frame,
            coffee_machine_subscription_frame_bytes(context, event));
        if (event->has_sensor_adc) {
            dict_store(item, MP_QSTR_sensor_adc,
                event->sensor_adc >= 0 ? mp_obj_new_int(event->sensor_adc) :
                mp_const_none);
        }
        return item;
    }

    const coffee_machine_event_t *source = event->source;
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(
            (coffee_builtin_signal_id_t)event->signal_id);
    const char *direction = coffee_machine_event_direction_name(
        source->direction);
    const mp_obj_t value = event->value_is_boolean ?
        mp_obj_new_bool(event->value != 0) : mp_obj_new_int(event->value);
    mp_obj_t item = mp_obj_new_dict(event->has_previous ? 12 : 11);
    coffee_machine_subscription_select_source(context, source);
    dict_store(item, MP_QSTR_sequence,
        mp_obj_new_int_from_uint(source->sequence));
    dict_store(item, MP_QSTR_frame_id,
        mp_obj_new_int_from_uint(source->frame_id));
    dict_store(item, MP_QSTR_direction,
        mp_obj_new_str(direction, strlen(direction)));
    dict_store(item, MP_QSTR_rx_us,
        (source->timing_flags & COFFEE_TIMING_RX) != 0 ?
        mp_obj_new_int_from_ull(source->rx_us) : mp_const_none);
    const char *kind_name = event_names[event->kind];
    dict_store(item, MP_QSTR_kind,
        mp_obj_new_str(kind_name, strlen(kind_name)));
    dict_store(item, MP_QSTR_signal,
        mp_obj_new_str(signal->name, strlen(signal->name)));
    dict_store(item, MP_QSTR_value, value);
    dict_store(item, MP_QSTR_view,
        mp_obj_new_str(view_names[event->view], strlen(view_names[event->view])));
    dict_store(item, MP_QSTR_frame,
        coffee_machine_subscription_frame_bytes(context, event));
    dict_store(item, MP_QSTR_original,
        coffee_machine_subscription_source_bytes(context, source, false));
    dict_store(item, MP_QSTR_output,
        coffee_machine_subscription_source_bytes(context, source, true));
    if (event->has_previous) {
        dict_store(item, MP_QSTR_previous, event->value_is_boolean ?
            mp_obj_new_bool(event->previous != 0) :
            mp_obj_new_int(event->previous));
    }
    return item;
}

static mp_obj_t coffee_uart_machine_events(size_t n_args,
                                            const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "machine_events expects after_sequence and limit"));
    }
    mp_int_t cursor_value = mp_obj_get_int(args[0]);
    if (args[0] == mp_const_true || args[0] == mp_const_false ||
        cursor_value < 0 || cursor_value > INT32_MAX) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "machine event sequence is out of range"));
    }
    uint32_t after_sequence = (uint32_t)cursor_value;
    uint8_t limit = (uint8_t)control_integer(args[1], 1,
        COFFEE_MACHINE_EVENT_BATCH_MAX, "machine event limit is out of range");
    coffee_machine_event_batch_t *batch =
        m_new(coffee_machine_event_batch_t, 1);
    if (!coffee_data_plane_machine_events(after_sequence, limit, batch)) {
        m_del(coffee_machine_event_batch_t, batch, 1);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native machine event reader is unavailable"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_newest_sequence,
        mp_obj_new_int_from_uint(batch->newest_sequence));
    dict_store(result, MP_QSTR_lost, mp_obj_new_int_from_uint(batch->lost));
    mp_obj_t records = mp_obj_new_list(0, NULL);
    for (uint8_t i = 0; i < batch->count; i++) {
        mp_obj_list_append(records,
            coffee_machine_event_source_object(&batch->records[i]));
    }
    dict_store(result, MP_QSTR_records, records);
    m_del(coffee_machine_event_batch_t, batch, 1);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_machine_events_obj,
                                           2, 2,
                                           coffee_uart_machine_events);

static mp_obj_t coffee_uart_machine_events_filtered(size_t n_args,
                                                      const mp_obj_t *args) {
    if (n_args != 7) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "machine_events_filtered expects cursor, limit, filters, view and baseline"));
    }
    mp_int_t cursor_value = mp_obj_get_int(args[0]);
    if (args[0] == mp_const_true || args[0] == mp_const_false ||
        cursor_value < 0 || cursor_value > INT32_MAX) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "machine event sequence is out of range"));
    }
    const uint32_t after_sequence = (uint32_t)cursor_value;
    const uint8_t limit = (uint8_t)control_integer(args[1], 1,
        COFFEE_MACHINE_EVENT_BATCH_MAX, "machine event limit is out of range");
    coffee_machine_subscription_filter_t filter = {
        (uint8_t)control_integer(args[2], 0, 255,
            "machine event direction mask is out of range"),
        (uint32_t)control_integer(args[3], 0,
            ((uint32_t)1U << COFFEE_BUILTIN_SIGNAL_COUNT) - 1U,
            "machine event signal mask is out of range"),
        (uint8_t)control_integer(args[4], 0, COFFEE_MACHINE_FILTER_ALL,
            "machine event kind mask is out of range"),
        (uint8_t)control_integer(args[5], 0,
            COFFEE_MACHINE_VIEW_COUNT - 1,
            "machine event view is out of range"),
    };
    coffee_machine_subscription_baseline_t baseline = {0};
    if (args[6] != mp_const_none) {
        mp_buffer_info_t state;
        mp_get_buffer_raise(args[6], &state, MP_BUFFER_READ);
        if (state.len != sizeof(baseline)) {
            mp_raise_ValueError(MP_ERROR_TEXT(
                "machine event baseline has the wrong size"));
        }
        memcpy(&baseline, state.buf, sizeof(baseline));
    }

    coffee_machine_event_batch_t *batch =
        m_new(coffee_machine_event_batch_t, 1);
    if (!coffee_data_plane_machine_events(after_sequence, limit, batch)) {
        m_del(coffee_machine_event_batch_t, batch, 1);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native machine event reader is unavailable"));
    }

    mp_obj_t records = mp_obj_new_list(0, NULL);
    coffee_machine_subscription_emit_context_t emit_context = {
        NULL, MP_OBJ_NULL, MP_OBJ_NULL,
    };
    coffee_subscription_cursor_t cursor = {.sequence = after_sequence};
    coffee_machine_subscription_event_t event;
    int32_t step;
    while ((step = coffee_machine_subscription_read(
            batch, &filter, &baseline, &cursor, &event)) > 0) {
        mp_obj_list_append(records,
            coffee_machine_subscription_event_object(&event, &emit_context));
    }
    if (step < 0) {
        m_del(coffee_machine_event_batch_t, batch, 1);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native machine event filter failed"));
    }

    mp_obj_t result = mp_obj_new_dict(5);
    dict_store(result, MP_QSTR_newest_sequence,
        mp_obj_new_int_from_uint(batch->newest_sequence));
    dict_store(result, MP_QSTR_lost,
        mp_obj_new_int_from_uint(batch->lost));
    dict_store(result, MP_QSTR_cursor,
        mp_obj_new_int_from_uint(cursor.sequence));
    dict_store(result, MP_QSTR_baseline,
        mp_obj_new_bytes((const uint8_t *)&baseline, sizeof(baseline)));
    dict_store(result, MP_QSTR_records, records);
    m_del(coffee_machine_event_batch_t, batch, 1);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_machine_events_filtered_obj, 7, 7,
    coffee_uart_machine_events_filtered);

static mp_obj_t coffee_uart_touch_events(size_t n_args,
                                         const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "touch_events expects after_sequence and limit"));
    }
    mp_int_t cursor_value = mp_obj_get_int(args[0]);
    if (args[0] == mp_const_true || args[0] == mp_const_false ||
        cursor_value < 0 || cursor_value > INT32_MAX) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "touch event sequence is out of range"));
    }
    uint8_t limit = (uint8_t)control_integer(args[1], 1,
        COFFEE_TOUCH_EVENT_BATCH_MAX, "touch event limit is out of range");
    coffee_touch_event_batch_t *batch =
        m_new(coffee_touch_event_batch_t, 1);
    if (!coffee_data_plane_touch_events((uint32_t)cursor_value, limit, batch)) {
        m_del(coffee_touch_event_batch_t, batch, 1);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native touch event reader is unavailable"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_newest_sequence,
        mp_obj_new_int_from_uint(batch->newest_sequence));
    dict_store(result, MP_QSTR_lost, mp_obj_new_int_from_uint(batch->lost));
    dict_store(result, MP_QSTR_display_rotation,
        mp_obj_new_int(batch->display_rotation));
    dict_store(result, MP_QSTR_display_width,
        mp_obj_new_int(batch->display_width));
    dict_store(result, MP_QSTR_display_height,
        mp_obj_new_int(batch->display_height));
    dict_store(result, MP_QSTR_display_geometry_generation,
        mp_obj_new_int_from_uint(batch->display_geometry_generation));
    mp_obj_t records = mp_obj_new_list(0, NULL);
    for (uint8_t i = 0; i < batch->count; ++i) {
        const coffee_touch_event_t *event = &batch->events[i];
        mp_obj_t item = mp_obj_new_dict(0);
        dict_store(item, MP_QSTR_sequence,
            mp_obj_new_int_from_uint(event->sequence));
        dict_store(item, MP_QSTR_display_rotation,
            mp_obj_new_int(event->display_rotation));
        dict_store(item, MP_QSTR_display_geometry_generation,
            mp_obj_new_int_from_uint(event->display_geometry_generation));
        dict_store(item, MP_QSTR_at_us, mp_obj_new_int_from_ull(event->at_us));
        dict_store(item, MP_QSTR_x, mp_obj_new_int(event->x));
        dict_store(item, MP_QSTR_y, mp_obj_new_int(event->y));
        dict_store(item, MP_QSTR_distance_x, mp_obj_new_int(event->distance_x));
        dict_store(item, MP_QSTR_distance_y, mp_obj_new_int(event->distance_y));
        dict_store(item, MP_QSTR_touch_count, mp_obj_new_int(event->touch_count));
        dict_store(item, MP_QSTR_pressed, mp_obj_new_bool(event->pressed));
        dict_store(item, MP_QSTR_was_pressed, mp_obj_new_bool(event->was_pressed));
        dict_store(item, MP_QSTR_was_released, mp_obj_new_bool(event->was_released));
        dict_store(item, MP_QSTR_was_clicked, mp_obj_new_bool(event->was_clicked));
        dict_store(item, MP_QSTR_center_button, mp_obj_new_bool(event->center_button));
        mp_obj_list_append(records, item);
    }
    dict_store(result, MP_QSTR_records, records);
    m_del(coffee_touch_event_batch_t, batch, 1);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_touch_events_obj,
                                            2, 2,
                                            coffee_uart_touch_events);

static mp_obj_t coffee_uart_capture_failure_status(
    const coffee_capture_storage_failure_t *failure) {
    if (failure->valid == 0) return mp_const_none;
    mp_obj_t result = mp_obj_new_dict(0);
#define STORE_CAPTURE_FAILURE_INT(name, member) \
    dict_store(result, MP_QSTR_##name, \
        mp_obj_new_int_from_ull(failure->member))
    STORE_CAPTURE_FAILURE_INT(occurred_monotonic_us,
                              occurred_monotonic_us);
    STORE_CAPTURE_FAILURE_INT(error_number, error_number);
    STORE_CAPTURE_FAILURE_INT(stream_error, stream_error);
    STORE_CAPTURE_FAILURE_INT(written_bytes, bytes_written);
    STORE_CAPTURE_FAILURE_INT(requested_bytes, bytes_requested);
    STORE_CAPTURE_FAILURE_INT(failed_latency_us, failed_latency_us);
    STORE_CAPTURE_FAILURE_INT(capture_queue_depth, capture_queue_depth);
    STORE_CAPTURE_FAILURE_INT(capture_queue_high_water,
                              capture_queue_high_water);
    STORE_CAPTURE_FAILURE_INT(capture_queue_dropped, capture_queue_dropped);
    STORE_CAPTURE_FAILURE_INT(shot_queue_depth, shot_queue_depth);
    STORE_CAPTURE_FAILURE_INT(shot_queue_high_water, shot_queue_high_water);
    STORE_CAPTURE_FAILURE_INT(shot_queue_dropped, shot_queue_dropped);
    STORE_CAPTURE_FAILURE_INT(sd_total_bytes, sd_total_bytes);
    STORE_CAPTURE_FAILURE_INT(sd_free_bytes, sd_free_bytes);
#undef STORE_CAPTURE_FAILURE_INT
    dict_store(result, MP_QSTR_sd_info_valid,
               mp_obj_new_bool(failure->sd_info_valid != 0));
    dict_store(result, MP_QSTR_path,
        failure->path[0] == '\0' ? mp_const_none :
        mp_obj_new_str(failure->path, strlen(failure->path)));
    return result;
}

static mp_obj_t coffee_uart_shot_store_failure_status(
    const coffee_shot_store_storage_failure_t *failure) {
    if (failure->valid == 0) return mp_const_none;
    mp_obj_t result = mp_obj_new_dict(0);
#define STORE_SHOT_FAILURE_INT(name, member) \
    dict_store(result, MP_QSTR_##name, \
        mp_obj_new_int_from_ull(failure->member))
    STORE_SHOT_FAILURE_INT(occurred_monotonic_us,
                           occurred_monotonic_us);
    STORE_SHOT_FAILURE_INT(result_code, result_code);
    STORE_SHOT_FAILURE_INT(extended_result_code, extended_result_code);
    STORE_SHOT_FAILURE_INT(capture_queue_depth, capture_queue_depth);
    STORE_SHOT_FAILURE_INT(capture_queue_high_water,
                            capture_queue_high_water);
    STORE_SHOT_FAILURE_INT(capture_queue_dropped, capture_queue_dropped);
    STORE_SHOT_FAILURE_INT(shot_queue_depth, shot_queue_depth);
    STORE_SHOT_FAILURE_INT(shot_queue_high_water, shot_queue_high_water);
    STORE_SHOT_FAILURE_INT(shot_queue_dropped, shot_queue_dropped);
    STORE_SHOT_FAILURE_INT(sd_total_bytes, sd_total_bytes);
    STORE_SHOT_FAILURE_INT(sd_free_bytes, sd_free_bytes);
#undef STORE_SHOT_FAILURE_INT
    dict_store(result, MP_QSTR_sd_info_valid,
               mp_obj_new_bool(failure->sd_info_valid != 0));
    dict_store(result, MP_QSTR_vfs_error,
        failure->vfs_error_valid == 0 ? mp_const_none :
        mp_obj_new_str(failure->vfs_error, strlen(failure->vfs_error)));
    return result;
}

static mp_obj_t __attribute__((noinline))
coffee_uart_storage_failure_diagnostics(void) {
    coffee_storage_failure_diagnostics_t diagnostics = {0};
    if (!coffee_data_plane_storage_failure_diagnostics(&diagnostics))
        return mp_const_none;
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_first_capture_failure,
        coffee_uart_capture_failure_status(&diagnostics.first_capture_failure));
    dict_store(result, MP_QSTR_first_shot_store_failure,
        coffee_uart_shot_store_failure_status(
            &diagnostics.first_shot_store_failure));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(
    coffee_uart_storage_failure_diagnostics_obj,
    coffee_uart_storage_failure_diagnostics);

static mp_obj_t coffee_uart_data_status(void) {
    coffee_data_plane_status_t status = {0};
    if (!coffee_data_plane_status(&status)) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native data-plane status is unavailable"));
    }
    const char *storage_state = status.storage_state == 1 ? "ready" :
        status.storage_state == 2 ? "degraded" : "starting";
    const char *shot_store_state = status.shot_store_state == 1 ? "ready" :
        status.shot_store_state == 2 ? "degraded" : "starting";
    mp_obj_t result = mp_obj_new_dict(0);
#define STORE_INT(name, member) dict_store(result, MP_QSTR_##name, mp_obj_new_int_from_ull(status.member))
    dict_store(result, MP_QSTR_reset_reason, mp_obj_new_int(esp_reset_reason()));
    const uint32_t internal_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    dict_store(result, MP_QSTR_internal_heap_free_bytes,
        mp_obj_new_int_from_uint(heap_caps_get_free_size(internal_caps)));
    dict_store(result, MP_QSTR_internal_heap_min_free_bytes,
        mp_obj_new_int_from_uint(heap_caps_get_minimum_free_size(internal_caps)));
    dict_store(result, MP_QSTR_internal_heap_largest_free_block,
        mp_obj_new_int_from_uint(heap_caps_get_largest_free_block(internal_caps)));
    dict_store(result, MP_QSTR_storage_state,
        mp_obj_new_str(storage_state, strlen(storage_state)));
    dict_store(result, MP_QSTR_storage_error,
        status.storage_error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.storage_error, strlen(status.storage_error)));
    dict_store(result, MP_QSTR_resource_history_state,
        mp_obj_new_int(status.resource_history_state));
    dict_store(result, MP_QSTR_resource_history_error,
        status.resource_history_error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.resource_history_error,
                       strlen(status.resource_history_error)));
    dict_store(result, MP_QSTR_shot_store_state,
        mp_obj_new_str(shot_store_state, strlen(shot_store_state)));
    STORE_INT(shot_history_revision, shot_history_revision);
    dict_store(result, MP_QSTR_shot_store_error,
        status.shot_store_error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.shot_store_error,
                       strlen(status.shot_store_error)));
    dict_store(result, MP_QSTR_storage_operation,
        status.storage_operation[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.storage_operation,
                       strlen(status.storage_operation)));
STORE_INT(storage_stack_min_free_bytes, storage_stack_min_free_bytes);
    dict_store(result, MP_QSTR_active_path,
        status.active_path[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.active_path, strlen(status.active_path)));
STORE_INT(log_total_bytes, log_total_bytes);
STORE_INT(log_files, log_files);
STORE_INT(log_pruned_files, log_pruned_files);
STORE_INT(resource_history_files, resource_history_files);
STORE_INT(resource_history_queue_depth, resource_history_queue_depth);
STORE_INT(resource_history_queue_high_water,
          resource_history_queue_high_water);
STORE_INT(resource_history_dropped, resource_history_dropped);
STORE_INT(resource_history_errors, resource_history_errors);
STORE_INT(resource_history_rows, resource_history_rows);
STORE_INT(resource_history_recovered_tails,
          resource_history_recovered_tails);
STORE_INT(resource_history_last_write_us, resource_history_last_write_us);
STORE_INT(resource_history_max_write_us, resource_history_max_write_us);
STORE_INT(resource_history_total_bytes, resource_history_total_bytes);
STORE_INT(storage_queue_depth, storage_queue_depth);
STORE_INT(storage_queue_high_water, storage_queue_high_water);
STORE_INT(storage_dropped_records, storage_dropped_records);
STORE_INT(shot_queue_depth, shot_queue_depth);
STORE_INT(shot_queue_high_water, shot_queue_high_water);
STORE_INT(shot_queue_dropped, shot_queue_dropped);
STORE_INT(shot_queue_capacity, shot_queue_capacity);
STORE_INT(shot_queue_last_drop_event, shot_queue_last_drop_event);
STORE_INT(shot_queue_last_drop_us, shot_queue_last_drop_us);
STORE_INT(shot_admission_dropped, shot_admission_dropped);
STORE_INT(shot_loss_generation, shot_loss_generation);
STORE_INT(storage_errors, storage_errors);
STORE_INT(storage_write_last_us, last_write_us);
STORE_INT(storage_write_max_us, max_write_us);
STORE_INT(storage_flush_last_us, last_flush_us);
STORE_INT(storage_flush_max_us, max_flush_us);
STORE_INT(display_renders, display_renders);
STORE_INT(display_skipped, display_skipped);
STORE_INT(display_stale_skipped, display_stale_skipped);
STORE_INT(display_manual_wakes, display_manual_wakes);
STORE_INT(display_awake, display_awake);
    dict_store(result, MP_QSTR_display_power_reason,
                     mp_obj_new_str(status.display_power_reason,
                                    strlen(status.display_power_reason)));
STORE_INT(display_sleep_transitions, display_sleep_transitions);
STORE_INT(display_wake_transitions, display_wake_transitions);
STORE_INT(display_last_sleep_us, display_last_sleep_us);
STORE_INT(display_last_wake_us, display_last_wake_us);
STORE_INT(display_last_sleep_uart_age_ms, display_last_sleep_uart_age_ms);
STORE_INT(display_uart_activity_us, display_uart_activity_us);
STORE_INT(display_sampled_at_us, display_sampled_at_us);
STORE_INT(display_errors, display_errors);
    STORE_INT(display_rotation, display_rotation);
    STORE_INT(display_rotation_requested, display_rotation_requested);
    STORE_INT(display_width, display_width);
    STORE_INT(display_height, display_height);
    STORE_INT(display_geometry_generation, display_geometry_generation);
    STORE_INT(display_rotation_pending, display_rotation_pending);
    STORE_INT(display_rotation_error, display_rotation_error);
STORE_INT(display_ui_generation, display_ui_generation);
STORE_INT(display_ui_errors, display_ui_errors);
STORE_INT(display_ui_command_count, display_ui_command_count);
STORE_INT(display_ui_available, display_ui_available);
STORE_INT(display_ui_storage_available, display_ui_storage_available);
STORE_INT(display_ui_stale, display_ui_stale);
STORE_INT(display_ui_last_publish_us, display_ui_last_publish_us);
STORE_INT(display_render_last_us, last_render_us);
STORE_INT(display_push_last_us, last_push_us);
STORE_INT(display_render_max_us, max_render_us);
STORE_INT(display_push_max_us, max_push_us);
STORE_INT(telemetry_queue_depth, telemetry_queue_depth);
STORE_INT(telemetry_queue_high_water, telemetry_queue_high_water);
STORE_INT(telemetry_dropped_records, telemetry_dropped_records);
STORE_INT(scale_input_capacity, scale_input_capacity);
STORE_INT(scale_input_depth, scale_input_depth);
STORE_INT(scale_input_high_water, scale_input_high_water);
STORE_INT(scale_input_dropped, scale_input_dropped);
STORE_INT(scale_pending_capacity, scale_pending_capacity);
STORE_INT(scale_pending_depth, scale_pending_depth);
STORE_INT(scale_pending_high_water, scale_pending_high_water);
STORE_INT(scale_pending_dropped, scale_pending_dropped);
STORE_INT(pressure_input_capacity, pressure_input_capacity);
STORE_INT(pressure_input_depth, pressure_input_depth);
STORE_INT(pressure_input_high_water, pressure_input_high_water);
STORE_INT(pressure_input_dropped, pressure_input_dropped);
STORE_INT(pressure_pending_capacity, pressure_pending_capacity);
STORE_INT(pressure_pending_depth, pressure_pending_depth);
STORE_INT(pressure_pending_high_water, pressure_pending_high_water);
STORE_INT(pressure_pending_dropped, pressure_pending_dropped);
    const char *shot_phase = status.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ?
        "machine" : status.shot_live.phase == COFFEE_SHOT_LIVE_TAIL ?
        "tail" : "idle";
    dict_store(result, MP_QSTR_shot_live_phase,
        mp_obj_new_str(shot_phase, strlen(shot_phase)));
    dict_store(result, MP_QSTR_shot_live_id,
        status.shot_live.shot_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.shot_live.shot_id,
                       strlen(status.shot_live.shot_id)));
    STORE_INT(shot_live_scale_eligible, shot_live.scale_eligible);
    STORE_INT(shot_live_has_machine_end, shot_live.has_machine_end);
    STORE_INT(shot_live_start_monotonic_us, shot_live.start_monotonic_us);
    STORE_INT(shot_live_machine_end_us, shot_live.machine_end_us);
    STORE_INT(shot_live_has_cup_onset, shot_live.has_cup_onset);
    STORE_INT(shot_live_cup_onset_us, shot_live.cup_onset_us);
    STORE_INT(shot_live_has_bloom_start_us,
              shot_live.preinfusion.has_bloom_start_us);
    STORE_INT(shot_live_bloom_start_us,
              shot_live.preinfusion.bloom_start_us);
    STORE_INT(shot_live_has_bloom_end_us,
              shot_live.preinfusion.has_bloom_end_us);
    STORE_INT(shot_live_bloom_end_us,
              shot_live.preinfusion.bloom_end_us);
    STORE_INT(shot_live_has_normal_brew_start_us,
              shot_live.preinfusion.has_normal_brew_start_us);
    STORE_INT(shot_live_normal_brew_start_us,
              shot_live.preinfusion.normal_brew_start_us);
    STORE_INT(shot_live_preinfusion_failure_reason,
              shot_live.preinfusion.failure_reason);
    STORE_INT(shot_live_preinfusion_stop_request_failed,
              shot_live.preinfusion.stop_request_failed);
    STORE_INT(shot_live_has_last_weight_delta,
              shot_live.has_last_weight_delta);
    dict_store(result, MP_QSTR_shot_live_last_weight_delta_cg,
        status.shot_live.has_last_weight_delta ?
        mp_obj_new_int(status.shot_live.last_weight_delta_cg) : mp_const_none);
    STORE_INT(shot_live_scale_quality_flags,
              shot_live.scale_quality_flags);
    STORE_INT(shot_live_scale_tail_reason,
              shot_live.scale_tail_reason);
    STORE_INT(shot_live_scale_policy_revision,
              shot_live.scale_policy_revision);
    STORE_INT(shot_live_tail_deadline_us, shot_live.tail_deadline_us);
STORE_INT(touch_input_available, touch_input_available);
STORE_INT(touch_events_overwritten, touch_events_overwritten);
#undef STORE_INT
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_data_status_obj,
                                 coffee_uart_data_status);

static mp_obj_t coffee_uart_resource_heap_snapshot(void) {
    const uint32_t psram_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const size_t psram_total_bytes = heap_caps_get_total_size(psram_caps);
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_psram_heap_available,
        psram_total_bytes != 0 ? mp_const_true : mp_const_false);
    dict_store(result, MP_QSTR_psram_heap_free_bytes,
        psram_total_bytes != 0 ?
        mp_obj_new_int_from_uint(heap_caps_get_free_size(psram_caps)) :
        mp_const_none);
    dict_store(result, MP_QSTR_psram_heap_min_free_bytes,
        psram_total_bytes != 0 ?
        mp_obj_new_int_from_uint(heap_caps_get_minimum_free_size(psram_caps)) :
        mp_const_none);
    dict_store(result, MP_QSTR_psram_heap_largest_free_block,
        psram_total_bytes != 0 ?
        mp_obj_new_int_from_uint(heap_caps_get_largest_free_block(psram_caps)) :
        mp_const_none);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_resource_heap_snapshot_obj,
                                 coffee_uart_resource_heap_snapshot);

static mp_obj_t coffee_uart_live_data_status(void) {
    coffee_data_plane_status_t status = {0};
    if (!coffee_data_plane_status(&status)) {
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native data-plane status is unavailable"));
    }
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_shot_history_revision,
        mp_obj_new_int_from_uint(status.shot_history_revision));
    dict_store(result, MP_QSTR_active_path,
        status.active_path[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.active_path, strlen(status.active_path)));
    const char *phase = status.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ?
        "machine" : status.shot_live.phase == COFFEE_SHOT_LIVE_TAIL ?
        "tail" : "idle";
    dict_store(result, MP_QSTR_shot_live_phase,
        mp_obj_new_str(phase, strlen(phase)));
    dict_store(result, MP_QSTR_shot_live_id,
        status.shot_live.shot_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status.shot_live.shot_id,
                       strlen(status.shot_live.shot_id)));
    dict_store(result, MP_QSTR_shot_live_has_machine_end,
        mp_obj_new_int(status.shot_live.has_machine_end));
    dict_store(result, MP_QSTR_shot_live_start_monotonic_us,
        mp_obj_new_int_from_ull(status.shot_live.start_monotonic_us));
    dict_store(result, MP_QSTR_shot_live_machine_end_us,
        mp_obj_new_int_from_ull(status.shot_live.machine_end_us));
    dict_store(result, MP_QSTR_shot_live_has_cup_onset,
        mp_obj_new_int(status.shot_live.has_cup_onset));
    dict_store(result, MP_QSTR_shot_live_cup_onset_us,
        mp_obj_new_int_from_ull(status.shot_live.cup_onset_us));
    dict_store(result, MP_QSTR_native_request_valid,
        mp_obj_new_bool(status.native_request_valid != 0));
    dict_store(result, MP_QSTR_native_request_requested_monotonic_us,
        mp_obj_new_int_from_ull(
            status.native_request_requested_monotonic_us));
    dict_store(result, MP_QSTR_native_request_shot_id,
        status.native_request_valid && status.native_request_shot_id[0] != '\0' ?
        mp_obj_new_str(status.native_request_shot_id,
            strlen(status.native_request_shot_id)) : mp_const_none);
    return result;
}
