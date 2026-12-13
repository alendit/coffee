static bool coffee_display_ui_name_is(mp_obj_t object, const char *expected) {
    if (!mp_obj_is_str(object)) return false;
    size_t length = 0;
    const char *value = mp_obj_str_get_data(object, &length);
    return length == strlen(expected) && memcmp(value, expected, length) == 0;
}

static bool coffee_display_ui_integer(mp_obj_t object, int minimum,
                                      int maximum, int16_t *output) {
    if (object == mp_const_true || object == mp_const_false ||
        !mp_obj_is_small_int(object)) return false;
    mp_int_t value = mp_obj_get_int(object);
    if (value < minimum || value > maximum) return false;
    *output = (int16_t)value;
    return true;
}

static bool coffee_display_ui_u32(mp_obj_t object, int16_t *low,
                                  int16_t *high) {
    if (low == NULL || high == NULL || object == mp_const_true ||
        object == mp_const_false || !mp_obj_is_small_int(object)) return false;
    mp_int_t value = mp_obj_get_int(object);
    if (value < 0 || value > 0x3fffffff) return false;
    uint32_t encoded = (uint32_t)value;
    uint16_t low_bits = (uint16_t)encoded;
    uint16_t high_bits = (uint16_t)(encoded >> 16);
    memcpy(low, &low_bits, sizeof(low_bits));
    memcpy(high, &high_bits, sizeof(high_bits));
    return true;
}

static bool coffee_display_ui_color(mp_obj_t object, uint16_t *output) {
    if (object == mp_const_true || object == mp_const_false) return false;
    if (!mp_obj_is_small_int(object)) {
        return mp_obj_is_exact_type(object, &mp_type_int) &&
            mp_obj_int_sign(object) >= 0 &&
            mp_obj_int_to_bytes_impl(object, false, sizeof(*output), (byte *)output);
    }
    mp_int_t value = mp_obj_get_int(object);
    if (value < 0 || value > 65535) return false;
    *output = (uint16_t)value;
    return true;
}

static bool coffee_display_ui_text(mp_obj_t object, char *output,
                                  size_t capacity) {
    if (!mp_obj_is_str(object)) return false;
    size_t length = 0;
    const char *value = mp_obj_str_get_data(object, &length);
    if (!coffee_display_ui_text_valid(value, length, capacity)) return false;
    memcpy(output, value, length);
    output[length] = '\0';
    return true;
}

static bool coffee_display_ui_graph_bytes(mp_obj_t object, uint8_t *output,
                                         size_t expected_length) {
    if (output == NULL || !mp_obj_is_type(object, &mp_type_bytes))
        return false;
    mp_buffer_info_t buffer;
    mp_get_buffer_raise(object, &buffer, MP_BUFFER_READ);
    if (buffer.len != expected_length) return false;
    memcpy(output, buffer.buf, expected_length);
    return true;
}

static bool coffee_display_ui_parse_task_graph(
    mp_obj_t *items, size_t length,
    coffee_display_ui_command_t *command,
    coffee_display_ui_graph_t *graph) {
    if (items == NULL || command == NULL || graph == NULL ||
        (length != 7 && length != 8 && length != 11 && length != 13))
        return false;
    int16_t *args = command->args;
    int16_t *graph_args = command->payload.graph_args;
    command->opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
    if (length == 7) {
        graph_args[0] = graph_args[1] = graph_args[2] =
            graph_args[3] = graph_args[4] = graph_args[5] =
            graph_args[6] = graph_args[7] = 0;
        memset(graph->pressure_trace, 0xfe, sizeof(graph->pressure_trace));
        return coffee_display_ui_graph_bytes(
                   items[1], graph->trace,
                   COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES) &&
               coffee_display_ui_graph_bytes(
                   items[2], graph->pump_trace,
                   COFFEE_DISPLAY_UI_GRAPH_BINS) &&
               coffee_display_ui_integer(items[3], 0, 15, &args[0]) &&
               coffee_display_ui_integer(items[4], -32768, 1500, &args[1]) &&
               coffee_display_ui_u32(items[5], &args[2], &args[3]) &&
               coffee_display_ui_u32(items[6], &args[4], &args[5]);
    }
    if (!coffee_display_ui_graph_bytes(
            items[1], graph->trace,
            COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES) ||
        !coffee_display_ui_graph_bytes(
            items[2], graph->pump_trace,
            COFFEE_DISPLAY_UI_GRAPH_BINS) ||
        !coffee_display_ui_graph_bytes(
            items[3], graph->pressure_trace,
            COFFEE_DISPLAY_UI_GRAPH_BINS) ||
        !coffee_display_ui_integer(items[4], 0, 31, &args[0]) ||
        !coffee_display_ui_integer(items[5], -32768, 1500, &args[1]) ||
        !coffee_display_ui_u32(items[6], &args[2], &args[3]) ||
        !coffee_display_ui_u32(items[7], &args[4], &args[5])) return false;
    if (length == 8) {
        graph_args[0] = graph_args[1] = graph_args[2] =
            graph_args[3] = graph_args[4] = graph_args[5] =
            graph_args[6] = graph_args[7] = 0;
        return true;
    }
    if (!coffee_display_ui_u32(items[8], &graph_args[0], &graph_args[1]) ||
        !coffee_display_ui_u32(items[9], &graph_args[2], &graph_args[3]) ||
        !coffee_display_ui_integer(items[10], 0, 1, &graph_args[4]))
        return false;
    if (length == 11) {
        graph_args[5] = graph_args[6] = graph_args[7] = 0;
    } else if (!coffee_display_ui_u32(items[11], &graph_args[5],
                                     &graph_args[6]) ||
               !coffee_display_ui_integer(items[12], 0, 1,
                                          &graph_args[7])) {
        return false;
    }
    const uint32_t bloom_start = (uint16_t)graph_args[0] |
        ((uint32_t)(uint16_t)graph_args[1] << 16);
    const uint32_t bloom_end = (uint16_t)graph_args[2] |
        ((uint32_t)(uint16_t)graph_args[3] << 16);
    return graph_args[4] == 0 || bloom_end > bloom_start;
}

static bool coffee_display_ui_sequence(mp_obj_t object, mp_obj_t **items,
                                       size_t *length) {
    if (mp_obj_is_type(object, &mp_type_list)) {
        mp_obj_list_t *list = MP_OBJ_TO_PTR(object);
        *items = list->items;
        *length = list->len;
        return true;
    }
    if (mp_obj_is_type(object, &mp_type_tuple)) {
        mp_obj_tuple_t *tuple = MP_OBJ_TO_PTR(object);
        *items = tuple->items;
        *length = tuple->len;
        return true;
    }
    return false;
}

static double coffee_ready_number(mp_obj_t value) {
    if (value == mp_const_true || value == mp_const_false ||
        (!mp_obj_is_int(value) && !mp_obj_is_float(value))) return NAN;
    return mp_obj_get_float(value);
}

static int coffee_ready_command(void *context, unsigned kind,
                                  int x, int y, int x2, int y2,
                                  uint16_t color, const char *text) {
    if (kind == COFFEE_CHART_MEASURE) return (int)strlen(text) * 8;
    mp_obj_t *commands = context;
    mp_obj_t items[6];
    size_t length = 0;
    if (kind == COFFEE_CHART_FONT) {
        items[0] = MP_OBJ_NEW_QSTR(MP_QSTR_setFont);
        items[1] = mp_obj_new_str(text, strlen(text));
        length = 2;
    } else if (kind == COFFEE_CHART_COLOR) {
        items[0] = MP_OBJ_NEW_QSTR(MP_QSTR_setTextColor);
        items[1] = mp_obj_new_int(color);
        items[2] = mp_obj_new_int(kDisplayBackground);
        length = 3;
    } else if (kind == COFFEE_CHART_TEXT || kind == COFFEE_CHART_TEXT_RIGHT) {
        items[0] = kind == COFFEE_CHART_TEXT ?
            MP_OBJ_NEW_QSTR(MP_QSTR_drawString) : MP_OBJ_NEW_QSTR(MP_QSTR_drawRightString);
        items[1] = mp_obj_new_str(text, strlen(text));
        items[2] = mp_obj_new_int(x);
        items[3] = mp_obj_new_int(y);
        length = 4;
    } else {
        items[0] = kind == COFFEE_CHART_LINE ?
            MP_OBJ_NEW_QSTR(MP_QSTR_drawLine) : MP_OBJ_NEW_QSTR(MP_QSTR_fillCircle);
        items[1] = mp_obj_new_int(x);
        items[2] = mp_obj_new_int(y);
        items[3] = mp_obj_new_int(x2);
        if (kind == COFFEE_CHART_LINE) items[4] = mp_obj_new_int(y2);
        length = kind == COFFEE_CHART_LINE ? 6 : 5;
        items[length - 1] = mp_obj_new_int(color);
    }
    mp_obj_list_append(*commands, mp_obj_new_list(length, items));
    return 0;
}

static mp_obj_t coffee_uart_display_ready_graph(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    double temperatures[COFFEE_GRAPH_POINTS], heaters[COFFEE_GRAPH_POINTS];
    size_t counts[2] = {0, 0};
    double *channels[2] = {temperatures, heaters};
    for (size_t channel = 0; channel < 2; ++channel) {
        mp_obj_t *items = NULL;
        size_t length = 0;
        if (!coffee_display_ui_sequence(args[channel], &items, &length)) continue;
        counts[channel] = length > COFFEE_GRAPH_POINTS ? COFFEE_GRAPH_POINTS : length;
        for (size_t i = 0; i < counts[channel]; ++i)
            channels[channel][i] = coffee_ready_number(items[i]);
    }
    int16_t width = 0, height = 0;
    if (!coffee_display_ui_integer(args[3], 240, 320, &width) ||
        !coffee_display_ui_integer(args[4], 240, 320, &height) ||
        !((width == 320 && height == 240) || (width == 240 && height == 320)))
        mp_raise_ValueError(MP_ERROR_TEXT("unsupported ready graph geometry"));
    mp_obj_t commands = mp_obj_new_list(0, NULL);
    coffee_ready_graph_emit(temperatures, counts[0], heaters, counts[1],
        coffee_ready_number(args[2]), width, height, coffee_ready_command, &commands);
    return commands;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_display_ready_graph_obj,
    5, 5, coffee_uart_display_ready_graph);

static bool coffee_display_ui_bound_color(mp_obj_t object,
                                          coffee_display_ui_command_t *command) {
    mp_obj_t *items = NULL;
    size_t length = 0;
    if (!coffee_display_ui_sequence(object, &items, &length))
        return coffee_display_ui_color(object, &command->color);
    if ((length != 1 && length != 3) || !mp_obj_is_str(items[0])) return false;
    command->binding = coffee_display_field(mp_obj_str_get_str(items[0]));
    if (length == 1) {
        command->reserved = 1;
        return command->binding != 0;
    }
    return command->binding != 0 &&
        coffee_display_ui_color(items[1], &command->color) &&
        coffee_display_ui_color(items[2], &command->alternate_color);
}

static bool coffee_display_ui_parse_command(mp_obj_t object,
                                            coffee_display_ui_command_t *command,
                                            coffee_display_ui_graph_t *graph) {
    mp_obj_t *items = NULL;
    size_t length = 0;
    memset(command, 0, sizeof(*command));
    if (!coffee_display_ui_sequence(object, &items, &length) || length == 0) {
        return false;
    }
    mp_obj_t name = items[0];
    int16_t *args = command->args;
    if (coffee_display_ui_name_is(name, "when") && length == 3) {
        if (!mp_obj_is_str(items[1]) ||
            (items[2] != mp_const_true && items[2] != mp_const_false)) return false;
        command->opcode = COFFEE_DISPLAY_UI_WHEN;
        command->binding = coffee_display_field(mp_obj_str_get_str(items[1]));
        args[1] = items[2] == mp_const_true;
        return command->binding != 0;
    }
    if (coffee_display_ui_name_is(name, "endWhen") && length == 1) {
        command->opcode = COFFEE_DISPLAY_UI_END_WHEN;
        return true;
    }
    if (coffee_display_ui_name_is(name, "drawReadyGraph") && length == 1) {
        command->opcode = COFFEE_DISPLAY_UI_READY_GRAPH;
        return true;
    }
    if (coffee_display_ui_name_is(name, "drawTemperatureGraph") && length == 1) {
        command->opcode = COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH;
        return true;
    }
    if (coffee_display_ui_name_is(name, "drawLiveGraph") && length == 1) {
        command->opcode = COFFEE_DISPLAY_UI_LIVE_GRAPH;
        return true;
    }
    if (coffee_display_ui_name_is(name, "drawPlan") && length == 1) {
        command->opcode = COFFEE_DISPLAY_UI_PLAN;
        return true;
    }
    if (coffee_display_ui_name_is(name, "drawStatistics") && length == 1) {
        command->opcode = COFFEE_DISPLAY_UI_STATISTICS;
        return true;
    }
    if (coffee_display_ui_name_is(name, "drawValue") && length == 7) {
        if (!mp_obj_is_str(items[1])) return false;
        command->opcode = COFFEE_DISPLAY_UI_TEXT;
        command->binding = coffee_display_field(mp_obj_str_get_str(items[1]));
        if (!command->binding ||
            !coffee_display_ui_text(items[2], command->payload.text,
                                    sizeof(command->payload.text)) ||
            !coffee_display_ui_text(items[3], (char *)&args[2], 8)) return false;
        /* A bound value accepts one numeric conversion or one string
         * conversion. Validate this once, before native snprintf consumes it. */
        if (!coffee_display_value_format(command->payload.text,
                command->binding >= COFFEE_DISPLAY_FIELD_recipe_name)) return false;
        if (items[6] == mp_const_true) command->opcode = COFFEE_DISPLAY_UI_TEXT_RIGHT;
        else if (items[6] != mp_const_false) return false;
        return coffee_display_ui_integer(items[4], 0, COFFEE_DISPLAY_MAX_WIDTH - 1, &args[0]) &&
            coffee_display_ui_integer(items[5], 0, COFFEE_DISPLAY_MAX_HEIGHT - 1, &args[1]);
    }
    if (coffee_display_ui_name_is(name, "fillScreen") && length == 2) {
        command->opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
        return coffee_display_ui_color(items[1], &command->color);
    }
    if (coffee_display_ui_name_is(name, "setTextWrap") && length == 2) {
        command->opcode = COFFEE_DISPLAY_UI_TEXT_WRAP;
        if (items[1] != mp_const_true && items[1] != mp_const_false) return false;
        args[0] = items[1] == mp_const_true ? 1 : 0;
        return true;
    }
    if (coffee_display_ui_name_is(name, "setTextColor") && length == 3) {
        command->opcode = COFFEE_DISPLAY_UI_TEXT_COLOR;
        return coffee_display_ui_bound_color(items[1], command) &&
               coffee_display_ui_color(items[2], &command->background_color);
    }
    if (coffee_display_ui_name_is(name, "setFont") && length == 2) {
        command->opcode = COFFEE_DISPLAY_UI_FONT;
        if (!mp_obj_is_str(items[1])) return false;
        size_t font_length = 0;
        const char *font_name = mp_obj_str_get_data(items[1], &font_length);
        uint8_t font = 0;
        if (!coffee_display_ui_font_name(font_name, font_length, &font))
            return false;
        command->font = font;
        return true;
    }
    if (coffee_display_ui_name_is(name, "setTextSize") && length == 2) {
        command->opcode = COFFEE_DISPLAY_UI_TEXT_SIZE;
        float value;
        if (mp_obj_is_float(items[1])) {
            value = (float)mp_obj_get_float(items[1]);
        } else {
            int16_t integer = 0;
            if (!coffee_display_ui_integer(items[1], 1, 4, &integer)) return false;
            value = (float)integer;
        }
        if (!isfinite(value) || value < 0.25f || value > 4.0f) return false;
        args[0] = (int16_t)(value * 1000.0f + 0.5f);
        return true;
    }
    if ((coffee_display_ui_name_is(name, "drawString") ||
         coffee_display_ui_name_is(name, "drawRightString")) && length == 4) {
        command->opcode = coffee_display_ui_name_is(name, "drawString") ?
            COFFEE_DISPLAY_UI_TEXT : COFFEE_DISPLAY_UI_TEXT_RIGHT;
        return coffee_display_ui_text(items[1], command->payload.text,
                   sizeof(command->payload.text)) &&
               coffee_display_ui_integer(items[2], 0,
                   COFFEE_DISPLAY_MAX_WIDTH - 1, &args[0]) &&
               coffee_display_ui_integer(items[3], 0,
                   COFFEE_DISPLAY_MAX_HEIGHT - 1, &args[1]);
    }
    if (length == 6 && (coffee_display_ui_name_is(name, "drawLine") ||
                        coffee_display_ui_name_is(name, "drawSmoothLine"))) {
        command->opcode = COFFEE_DISPLAY_UI_LINE;
        args[4] = coffee_display_ui_name_is(name, "drawSmoothLine");
        return coffee_display_ui_integer(items[1], 0,
                   COFFEE_DISPLAY_MAX_WIDTH - 1, &args[0]) &&
               coffee_display_ui_integer(items[2], 0,
                   COFFEE_DISPLAY_MAX_HEIGHT - 1, &args[1]) &&
               coffee_display_ui_integer(items[3], 0,
                   COFFEE_DISPLAY_MAX_WIDTH - 1, &args[2]) &&
               coffee_display_ui_integer(items[4], 0,
                   COFFEE_DISPLAY_MAX_HEIGHT - 1, &args[3]) &&
               coffee_display_ui_bound_color(items[5], command);
    }
    if ((coffee_display_ui_name_is(name, "drawCircle") ||
         coffee_display_ui_name_is(name, "fillCircle")) && length == 5) {
        command->opcode = coffee_display_ui_name_is(name, "drawCircle") ?
            COFFEE_DISPLAY_UI_CIRCLE : COFFEE_DISPLAY_UI_FILL_CIRCLE;
        return coffee_display_ui_integer(items[1], 0,
                   COFFEE_DISPLAY_MAX_WIDTH - 1, &args[0]) &&
               coffee_display_ui_integer(items[2], 0,
                   COFFEE_DISPLAY_MAX_HEIGHT - 1, &args[1]) &&
               coffee_display_ui_integer(items[3], 0, 32, &args[2]) &&
               coffee_display_ui_bound_color(items[4], command);
    }
    if (coffee_display_ui_name_is(name, "drawArc") && length == 8) {
        command->opcode = COFFEE_DISPLAY_UI_ARC;
        return coffee_display_ui_integer(items[1], 0,
                   COFFEE_DISPLAY_MAX_WIDTH - 1, &args[0]) &&
               coffee_display_ui_integer(items[2], 0,
                   COFFEE_DISPLAY_MAX_HEIGHT - 1, &args[1]) &&
               coffee_display_ui_integer(items[3], 0, 32, &args[2]) &&
               coffee_display_ui_integer(items[4], 0, 32, &args[3]) &&
               coffee_display_ui_integer(items[5], 0, 360, &args[4]) &&
               coffee_display_ui_integer(items[6], 0, 360, &args[5]) &&
               coffee_display_ui_bound_color(items[7], command);
    }
    if (coffee_display_ui_name_is(name, "drawTaskGraph") &&
        (length == 7 || length == 8 || length == 11 || length == 13)) {
        return coffee_display_ui_parse_task_graph(items, length,
                                                  command, graph);
    }
    return false;
}

static int coffee_display_ui_parse_begin(mp_obj_t object,
                                         coffee_display_ui_command_t **commands,
                                         const coffee_display_ui_graph_t **graph,
                                         size_t *count) {
    if (commands == NULL || graph == NULL || count == NULL) return 0;
    *commands = NULL;
    *graph = NULL;
    *count = 0;
    coffee_display_ui_command_t *parse_buffer =
        coffee_data_plane_display_ui_parser_buffer();
    coffee_display_ui_graph_t *graph_buffer =
        coffee_data_plane_display_ui_graph_parser_buffer();
    if (parse_buffer == NULL || graph_buffer == NULL) return -2;
    bool acquired = false;
    portENTER_CRITICAL(&coffee_display_ui_parser_mux);
    if (!coffee_display_ui_parser_busy) {
        coffee_display_ui_parser_busy = true;
        acquired = true;
    }
    portEXIT_CRITICAL(&coffee_display_ui_parser_mux);
    if (!acquired) return -1;

    memset(graph_buffer, 0, sizeof(*graph_buffer));
    mp_obj_t *items = NULL;
    size_t length = 0;
    bool valid = coffee_display_ui_sequence(object, &items, &length) &&
        length > 0 && length <= COFFEE_DISPLAY_UI_MAX_COMMANDS;
    bool graph_seen = false;
    uint16_t condition_stack[COFFEE_DISPLAY_UI_MAX_COMMANDS];
    size_t condition_depth = 0;
    for (size_t i = 0; valid && i < length; ++i) {
        valid = coffee_display_ui_parse_command(
            items[i], &parse_buffer[i], graph_buffer);
        if (valid && parse_buffer[i].opcode == COFFEE_DISPLAY_UI_TASK_GRAPH) {
            graph_seen = true;
        }
        if (valid && parse_buffer[i].opcode == COFFEE_DISPLAY_UI_WHEN)
            condition_stack[condition_depth++] = i;
        if (valid && parse_buffer[i].opcode == COFFEE_DISPLAY_UI_END_WHEN) {
            if (!condition_depth) valid = false;
            else parse_buffer[condition_stack[--condition_depth]].args[0] = i;
        }
    }
    if (condition_depth) valid = false;
    if (!valid) {
        portENTER_CRITICAL(&coffee_display_ui_parser_mux);
        coffee_display_ui_parser_busy = false;
        portEXIT_CRITICAL(&coffee_display_ui_parser_mux);
        return 0;
    }
    *commands = parse_buffer;
    *graph = graph_seen ? graph_buffer : NULL;
    *count = length;
    return 1;
}

static void coffee_display_ui_parse_end(void) {
    portENTER_CRITICAL(&coffee_display_ui_parser_mux);
    coffee_display_ui_parser_busy = false;
    portEXIT_CRITICAL(&coffee_display_ui_parser_mux);
}

static bool coffee_display_ui_geometry_generation(
    mp_obj_t object, uint32_t *generation) {
    if (generation == NULL || object == mp_const_true ||
        object == mp_const_false || !mp_obj_is_small_int(object)) return false;
    mp_int_t value = mp_obj_get_int(object);
    if (value < 0 || (uint64_t)value > UINT32_MAX) return false;
    *generation = (uint32_t)value;
    return true;
}

static mp_obj_t coffee_uart_display_ui_validate(size_t n_args,
                                                const mp_obj_t *args) {
    coffee_display_ui_command_t *commands = NULL;
    const coffee_display_ui_graph_t *graph = NULL;
    size_t count = 0;
    uint32_t geometry_generation = 0;
    if (n_args == 2 && !coffee_display_ui_geometry_generation(
            args[1], &geometry_generation)) return mp_const_false;
    if (coffee_display_ui_parse_begin(args[0], &commands, &graph, &count) != 1)
        return mp_const_false;
    bool valid = coffee_data_plane_display_ui_validate_for_geometry(
        commands, count, graph, geometry_generation);
    coffee_display_ui_parse_end();
    return valid ? mp_const_true : mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_display_ui_validate_obj,
                                 1, 2,
                                 coffee_uart_display_ui_validate);

static mp_obj_t coffee_uart_display_ui_publish(size_t n_args,
                                               const mp_obj_t *args) {
    coffee_display_ui_command_t *commands = NULL;
    const coffee_display_ui_graph_t *graph = NULL;
    size_t count = 0;
    uint32_t geometry_generation = 0;
    if (n_args == 2 && !coffee_display_ui_geometry_generation(
            args[1], &geometry_generation)) return mp_const_false;
    int parsed = coffee_display_ui_parse_begin(args[0], &commands, &graph,
                                               &count);
    if (parsed < 0) return mp_const_false;
    if (parsed == 0) {
        coffee_data_plane_display_ui_error();
        mp_raise_ValueError(MP_ERROR_TEXT("invalid or busy display command list"));
    }
    bool valid = coffee_data_plane_display_ui_validate_for_geometry(
        commands, count, graph, geometry_generation);
    if (!valid) {
        coffee_display_ui_parse_end();
        coffee_data_plane_display_ui_error();
        mp_raise_ValueError(MP_ERROR_TEXT("display command list is out of bounds"));
    }
    MP_THREAD_GIL_EXIT();
    bool submitted = coffee_data_plane_display_ui_submit_for_geometry(
        commands, count, graph, geometry_generation);
    MP_THREAD_GIL_ENTER();
    coffee_display_ui_parse_end();
    return submitted ? mp_const_true : mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_display_ui_publish_obj,
                                 1, 2,
                                 coffee_uart_display_ui_publish);

static mp_obj_t coffee_display_member(mp_obj_t object, const char *name) {
    if (!mp_obj_is_type(object, &mp_type_dict)) return mp_const_none;
    mp_map_elem_t *element = mp_map_lookup(mp_obj_dict_get_map(object),
        mp_obj_new_str(name, strlen(name)), MP_MAP_LOOKUP);
    return element == NULL ? mp_const_none : element->value;
}

static mp_obj_t coffee_uart_display_model(void) {
    coffee_display_model_t model;
    if (!coffee_data_plane_display_model(&model)) return mp_const_none;
    mp_obj_t result = mp_obj_new_dict(0);
    mp_obj_t values = mp_obj_new_dict(0);
    char recipe_json[768];
    size_t recipe_length = coffee_shot_json_recipe(&model.recipe, recipe_json, sizeof(recipe_json));
    dict_store(result, MP_QSTR_recipe_json, mp_obj_new_str(recipe_json, recipe_length));
#define COFFEE_DISPLAY_PY_VALUE(name) \
    mp_obj_dict_store(values, MP_OBJ_NEW_QSTR(qstr_from_str(#name)), \
        isfinite(model.frame.value[COFFEE_DISPLAY_FIELD_##name]) ? \
        mp_obj_new_float(model.frame.value[COFFEE_DISPLAY_FIELD_##name]) : mp_const_none);
    COFFEE_DISPLAY_FIELDS(COFFEE_DISPLAY_PY_VALUE)
#undef COFFEE_DISPLAY_PY_VALUE
    dict_store(result, MP_QSTR_values, values);
    if (model.frame.stage_entries) {
        mp_obj_t starts = mp_obj_new_list(0, NULL);
        for (unsigned i = 0; i < model.frame.stage_entries; ++i)
            mp_obj_list_append(starts, mp_obj_new_int_from_uint(model.frame.stage_start_ms[i]));
        dict_store(result, MP_QSTR_stage_start_ms, starts);
    }
    const char *temperature_status = coffee_machine_temperature_label(model.frame.temperature_state);
    dict_store(result, MP_QSTR_temperature_status,
        mp_obj_new_str(temperature_status, strlen(temperature_status)));
    const char *views[] = {"standby", "ready", "brew", "result", "recipes", "history", "plan", "statistics"};
    dict_store(result, MP_QSTR_view, mp_obj_new_str(views[model.frame.view], strlen(views[model.frame.view])));
    dict_store(result, MP_QSTR_recipe_name, mp_obj_new_str(model.frame.recipe_name, strlen(model.frame.recipe_name)));
    dict_store(result, MP_QSTR_timestamp, mp_obj_new_str(model.frame.timestamp, strlen(model.frame.timestamp)));
    if (model.frame.view == COFFEE_DISPLAY_RESULT)
        dict_store(result, MP_QSTR_review_stop, mp_obj_new_str(model.frame.review_stop, strlen(model.frame.review_stop)));
    dict_store(result, MP_QSTR_shot_id, mp_obj_new_str(model.shot_id, strlen(model.shot_id)));
    dict_store(result, MP_QSTR_monotonic_us, mp_obj_new_int_from_ull(model.last_observed_us));
    dict_store(result, MP_QSTR_on_since_us, mp_obj_new_int_from_ull(model.on_since_us));
    dict_store(result, MP_QSTR_start_us, mp_obj_new_int_from_ull(model.machine_start_us));
    dict_store(result, MP_QSTR_normal_brew_start_us, model.normal_start_us ?
        mp_obj_new_int_from_ull(model.normal_start_us) : mp_const_none);
    dict_store(result, MP_QSTR_plot_start_us, mp_obj_new_int_from_ull(model.plot_start_us));
    dict_store(result, MP_QSTR_trace_revision, mp_obj_new_int_from_uint(model.trace_revision));
    dict_store(result, MP_QSTR_trace_target_s, mp_obj_new_float(model.frame.span_ms / 1000.0));
    dict_store(result, MP_QSTR_trace_observed_span_s, mp_obj_new_float(model.frame.observed_ms / 1000.0));
    dict_store(result, MP_QSTR_bloom_start_s, model.frame.bloom_start_ms ? mp_obj_new_float(model.frame.bloom_start_ms / 1000.0) : mp_const_none);
    dict_store(result, MP_QSTR_bloom_end_s, model.frame.bloom_end_ms ? mp_obj_new_float(model.frame.bloom_end_ms / 1000.0) : mp_const_none);
    dict_store(result, MP_QSTR_pump_start_s, model.frame.pump_start_ms ? mp_obj_new_float(model.frame.pump_start_ms / 1000.0) : mp_const_none);
    dict_store(result, MP_QSTR_trace, mp_obj_new_bytes(model.frame.graph.trace, sizeof(model.frame.graph.trace)));
    dict_store(result, MP_QSTR_weight_trace, mp_obj_new_bytes(model.frame.graph.weight_trace, sizeof(model.frame.graph.weight_trace)));
    dict_store(result, MP_QSTR_pump_trace, mp_obj_new_bytes(model.frame.graph.pump_trace, sizeof(model.frame.graph.pump_trace)));
    dict_store(result, MP_QSTR_pressure_trace, mp_obj_new_bytes(model.frame.graph.pressure_trace, sizeof(model.frame.graph.pressure_trace)));
    if (model.frame.stage_count)
        dict_store(result, MP_QSTR_target_pressure_trace, mp_obj_new_bytes(model.frame.graph.target_pressure_trace,
            sizeof(model.frame.graph.target_pressure_trace)));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_display_model_obj, coffee_uart_display_model);

static mp_obj_t coffee_uart_display_context(mp_obj_t object) {
    if (!mp_obj_is_type(object, &mp_type_dict)) mp_raise_TypeError(MP_ERROR_TEXT("display context must be a dictionary"));
    coffee_display_frame_t context = {0};
    for (unsigned i = 0; i < COFFEE_DISPLAY_FIELD_COUNT; ++i) context.value[i] = NAN;
    mp_obj_t values = coffee_display_member(object, "values");
#define COFFEE_DISPLAY_CONTEXT_VALUE(name) \
    context.value[COFFEE_DISPLAY_FIELD_##name] = coffee_ready_number(coffee_display_member(values, #name));
    COFFEE_DISPLAY_FIELDS(COFFEE_DISPLAY_CONTEXT_VALUE)
#undef COFFEE_DISPLAY_CONTEXT_VALUE
    mp_obj_t view = coffee_display_member(object, "view");
    context.view = coffee_display_ui_name_is(view, "statistics") ? COFFEE_DISPLAY_STATISTICS :
        coffee_display_ui_name_is(view, "brew") ? COFFEE_DISPLAY_BREW :
        coffee_display_ui_name_is(view, "result") ? COFFEE_DISPLAY_RESULT :
        coffee_display_ui_name_is(view, "recipes") ? COFFEE_DISPLAY_RECIPES :
        coffee_display_ui_name_is(view, "history") ? COFFEE_DISPLAY_HISTORY :
        coffee_display_ui_name_is(view, "plan") ? COFFEE_DISPLAY_PLAN : COFFEE_DISPLAY_READY;
    mp_obj_t name = coffee_display_member(object, "recipe_name");
    if (mp_obj_is_str(name)) coffee_display_ui_text(name, context.recipe_name, sizeof(context.recipe_name));
    name = coffee_display_member(object, "timestamp");
    if (mp_obj_is_str(name)) coffee_display_ui_text(name, context.timestamp, sizeof(context.timestamp));
    if (context.view == COFFEE_DISPLAY_PLAN) {
        mp_obj_t plan = coffee_display_member(object, "plan");
        coffee_display_ui_text(coffee_display_member(plan, "heading"),
            context.plan.heading, sizeof(context.plan.heading));
        context.plan.page = mp_obj_get_int(coffee_display_member(plan, "page"));
        context.plan.count = mp_obj_get_int(coffee_display_member(plan, "count"));
        size_t count;
        mp_obj_t *rows;
        mp_obj_get_array(coffee_display_member(plan, "rows"), &count, &rows);
        if (count > COFFEE_DISPLAY_PLAN_ROWS)
            mp_raise_ValueError(MP_ERROR_TEXT("too many display plan rows"));
        context.plan.row_count = count;
        for (size_t i = 0; i < count; ++i) {
            mp_obj_t *row;
            mp_obj_get_array_fixed_n(rows[i], 2, &row);
            for (size_t column = 0; column < 2; ++column) {
                if (!coffee_display_ui_text(row[column], context.plan.rows[i][column],
                        sizeof(context.plan.rows[i][column])))
                    mp_raise_ValueError(MP_ERROR_TEXT("invalid display plan text"));
            }
        }
    }
    mp_obj_t statistics = coffee_display_member(object, "statistics");
    if ((context.view == COFFEE_DISPLAY_READY || context.view == COFFEE_DISPLAY_STATISTICS) &&
        mp_obj_is_type(statistics, &mp_type_dict)) {
        coffee_display_statistics_t *target = &context.statistics;
        if (!coffee_display_ui_text(coffee_display_member(statistics, "status"),
                target->status, sizeof(target->status)))
            mp_raise_ValueError(MP_ERROR_TEXT("invalid display statistics status"));
        mp_obj_t loaded = coffee_display_member(statistics, "loaded");
        target->loaded = loaded == mp_const_true;
        if (target->loaded) {
            if (!coffee_display_ui_text(coffee_display_member(statistics, "today_count"),
                    target->today_count, sizeof(target->today_count)) ||
                !coffee_display_ui_text(coffee_display_member(statistics, "today_dose"),
                    target->today_dose, sizeof(target->today_dose)) ||
                !coffee_display_ui_text(coffee_display_member(statistics, "month_count"),
                    target->month_count, sizeof(target->month_count)) ||
                !coffee_display_ui_text(coffee_display_member(statistics, "month_dose"),
                    target->month_dose, sizeof(target->month_dose)) ||
                !coffee_display_ui_text(coffee_display_member(statistics, "date_label"),
                    target->date_label, sizeof(target->date_label)) ||
                !coffee_display_ui_text(coffee_display_member(statistics, "month_label"),
                    target->month_label, sizeof(target->month_label)) ||
                !coffee_display_ui_text(coffee_display_member(statistics, "month_name"),
                    target->month_name, sizeof(target->month_name)) ||
                !coffee_display_ui_text(coffee_display_member(statistics, "coverage_note"),
                    target->coverage_note, sizeof(target->coverage_note)))
                mp_raise_ValueError(MP_ERROR_TEXT("invalid display statistics text"));
            target->today_partial = coffee_display_member(statistics, "today_partial") == mp_const_true;
            target->month_partial = coffee_display_member(statistics, "month_partial") == mp_const_true;
            size_t count = 0;
            mp_obj_t *days = NULL;
            mp_obj_get_array(coffee_display_member(statistics, "day_counts"), &count, &days);
            if (!count || count > MP_ARRAY_SIZE(target->day_counts))
                mp_raise_ValueError(MP_ERROR_TEXT("invalid display statistics day count"));
            target->day_count = count;
            for (size_t i = 0; i < count; ++i) {
                if (!mp_obj_is_small_int(days[i]) || mp_obj_get_int(days[i]) < 0)
                    mp_raise_ValueError(MP_ERROR_TEXT("invalid display statistics day"));
                target->day_counts[i] = mp_obj_get_int(days[i]);
            }
            mp_obj_t *weeks = NULL;
            mp_obj_get_array(coffee_display_member(statistics, "weeks"), &count, &weeks);
            if (count > MP_ARRAY_SIZE(target->week_counts))
                mp_raise_ValueError(MP_ERROR_TEXT("too many display statistics weeks"));
            target->week_count = count;
            for (size_t i = 0; i < count; ++i) {
                mp_obj_t *week;
                mp_obj_get_array_fixed_n(weeks[i], 2, &week);
                if (!coffee_display_ui_text(week[0], target->week_labels[i],
                        sizeof(target->week_labels[i])) ||
                    week[1] == mp_const_true || week[1] == mp_const_false ||
                    !mp_obj_is_small_int(week[1]) ||
                    mp_obj_get_int(week[1]) < 0)
                    mp_raise_ValueError(MP_ERROR_TEXT("invalid display statistics week"));
                target->week_counts[i] = mp_obj_get_int(week[1]);
            }
        }
    }
    mp_obj_t mask = coffee_display_member(object, "graph_mask");
    mp_obj_t names = coffee_display_member(object, "stage_names");
    if (context.view == COFFEE_DISPLAY_BREW && names != mp_const_none) {
        size_t count;
        mp_obj_t *entries;
        mp_obj_get_array(names, &count, &entries);
        if (count > COFFEE_RECIPE_PROFILE_STAGES)
            mp_raise_ValueError(MP_ERROR_TEXT("too many stage names"));
        coffee_display_ui_text(coffee_display_member(object, "stage_recipe_id"),
            context.stage_labels.recipe_id, sizeof(context.stage_labels.recipe_id));
        context.stage_labels.revision = mp_obj_get_int(coffee_display_member(object, "stage_recipe_revision"));
        for (size_t i = 0; i < count; ++i)
            coffee_display_ui_text(entries[i], context.stage_labels.names[i], sizeof(context.stage_labels.names[i]));
    }
    mp_obj_t reason = coffee_display_member(object, "review_stop");
    if (reason != mp_const_none)
        coffee_display_ui_text(reason, context.review_stop, sizeof(context.review_stop));
    mp_obj_t selected = coffee_display_member(object, "inspected_stage");
    if (selected != mp_const_none) context.inspected_stage_plus_one = mp_obj_get_int(selected) + 1;
    mp_obj_t starts = coffee_display_member(object, "stage_start_ms");
    if (starts != mp_const_none) {
        size_t count;
        mp_obj_t *entries;
        mp_obj_get_array(starts, &count, &entries);
        int stages = mp_obj_get_int(coffee_display_member(object, "stage_count"));
        if (stages < 1 || stages > COFFEE_RECIPE_PROFILE_STAGES || count > (size_t)stages)
            mp_raise_ValueError(MP_ERROR_TEXT("invalid stage count"));
        context.stage_entries = count;
        context.stage_count = stages;
        for (size_t i = 0; i < count; ++i)
            context.stage_start_ms[i] = mp_obj_get_int(entries[i]);
        context.stage_end_ms = mp_obj_get_int(coffee_display_member(object, "stage_end_ms"));
    }
    context.graph_mask = mask == mp_const_none ? 31 : mp_obj_get_int(mask);
    double span = coffee_ready_number(coffee_display_member(object, "trace_target_s"));
    double observed = coffee_ready_number(coffee_display_member(object, "trace_observed_span_s"));
    context.span_ms = isfinite(span) && span > 0 ? span * 1000 : 40000;
    context.observed_ms = isfinite(observed) && observed >= 0 ? observed * 1000 : 0;
    mp_obj_t dismissed = coffee_display_member(object, "dismissed_result_start_us");
    if (dismissed != mp_const_none) {
        if (mp_obj_is_small_int(dismissed)) context.dismissed_result_start_us = mp_obj_get_int(dismissed);
        else if (!mp_obj_is_exact_type(dismissed, &mp_type_int) ||
            !mp_obj_int_to_bytes_impl(dismissed, false, sizeof(context.dismissed_result_start_us),
                (byte *)&context.dismissed_result_start_us))
            mp_raise_ValueError(MP_ERROR_TEXT("invalid result identity"));
    }
    double start = coffee_ready_number(coffee_display_member(object, "bloom_start_s"));
    double end = coffee_ready_number(coffee_display_member(object, "bloom_end_s"));
    double pump = coffee_ready_number(coffee_display_member(object, "pump_start_s"));
    context.bloom_start_ms = isfinite(start) ? start * 1000 : 0;
    context.bloom_end_ms = isfinite(end) ? end * 1000 : 0;
    context.pump_start_ms = isfinite(pump) ? pump * 1000 : 0;
    coffee_display_graph_clear(&context.graph);
    const char *trace_names[] = {"trace", "pump_trace", "pressure_trace", "weight_trace"};
    uint8_t *traces[] = {context.graph.trace, context.graph.pump_trace, context.graph.pressure_trace, context.graph.weight_trace};
    const size_t sizes[] = {sizeof(context.graph.trace), sizeof(context.graph.pump_trace), sizeof(context.graph.pressure_trace), sizeof(context.graph.weight_trace)};
    for (unsigned i = 0; i < 4; ++i) {
        mp_obj_t trace = coffee_display_member(object, trace_names[i]);
        if (trace == mp_const_none) continue;
        mp_buffer_info_t buffer;
        mp_get_buffer_raise(trace, &buffer, MP_BUFFER_READ);
        if (buffer.len != sizes[i]) mp_raise_ValueError(MP_ERROR_TEXT("invalid display trace length"));
        memcpy(traces[i], buffer.buf, sizes[i]);
    }
    coffee_data_plane_display_context(&context);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_display_context_obj, coffee_uart_display_context);

static mp_obj_t coffee_uart_display_profile(void) {
    coffee_display_profile_t profile;
    coffee_data_plane_display_profile(&profile);
    mp_obj_t result = mp_obj_new_dict(0);
#define DISPLAY_COUNTER(name) dict_store(result, MP_QSTR_##name, mp_obj_new_int_from_ull(profile.name));
    DISPLAY_COUNTER(at_us) DISPLAY_COUNTER(cycles) DISPLAY_COUNTER(presentations)
    DISPLAY_COUNTER(prepare_us) DISPLAY_COUNTER(push_us)
#undef DISPLAY_COUNTER
    const uint32_t *arrays[] = {profile.cycle_intervals, profile.present_intervals, profile.prepare_times, profile.push_times};
    const qstr names[] = {MP_QSTR_cycle_intervals, MP_QSTR_present_intervals, MP_QSTR_prepare_times, MP_QSTR_push_times};
    for (unsigned index = 0; index < 4; ++index) {
        mp_obj_t items = mp_obj_new_list(0, NULL);
        for (unsigned bucket = 0; bucket < 64; ++bucket)
            mp_obj_list_append(items, mp_obj_new_int_from_uint(arrays[index][bucket]));
        dict_store(result, names[index], items);
    }
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_display_profile_obj, coffee_uart_display_profile);

static mp_obj_t coffee_uart_control_owner_wake(void) {
    coffee_data_plane_control_owner_wake();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_control_owner_wake_obj,
                                coffee_uart_control_owner_wake);

static mp_obj_t coffee_uart_asyncio_wake_main_task(void) {
    mp_hal_wake_main_task();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(
    coffee_uart_asyncio_wake_main_task_obj,
    coffee_uart_asyncio_wake_main_task);

static mp_obj_t coffee_uart_control_owner_wait(mp_obj_t timeout_object) {
    int32_t timeout_ms = -1;
    if (timeout_object != mp_const_none) {
        timeout_ms = (int32_t)control_integer(timeout_object, 0, INT32_MAX,
            "control owner wait timeout is out of range");
    }
    MP_THREAD_GIL_EXIT();
    const uint32_t wake_reasons =
        coffee_data_plane_control_owner_wait(timeout_ms);
    MP_THREAD_GIL_ENTER();
    return mp_obj_new_int_from_uint(wake_reasons);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_control_owner_wait_obj,
                                coffee_uart_control_owner_wait);

static mp_obj_t coffee_uart_display_ui_wake(mp_obj_t runtime_object,
                                             mp_obj_t seconds_object) {
    if (!mp_obj_is_str(runtime_object)) {
        mp_raise_TypeError(MP_ERROR_TEXT("expected_runtime must be a string"));
    }
    char expected_runtime[65];
    int16_t seconds;
    copy_text_arg(expected_runtime, sizeof(expected_runtime), runtime_object,
                  false);
    if (!coffee_display_ui_integer(seconds_object, 1, 30, &seconds)) {
        mp_raise_ValueError(MP_ERROR_TEXT("wake seconds must be an integer from 1 to 30"));
    }
    return coffee_data_plane_display_ui_wake(
        expected_runtime, (uint8_t)seconds) ? mp_const_true : mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_display_ui_wake_obj,
                                 coffee_uart_display_ui_wake);

static mp_obj_t coffee_uart_display_rotation_initialize(mp_obj_t rotation_object) {
    int16_t rotation;
    if (!coffee_display_ui_integer(rotation_object, 0, 3, &rotation)) {
        mp_raise_ValueError(MP_ERROR_TEXT("display rotation must be from 0 to 3"));
    }
    return coffee_data_plane_display_rotation_initialize(
        (uint8_t)rotation) ? mp_const_true : mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_display_rotation_initialize_obj,
                                 coffee_uart_display_rotation_initialize);

static mp_obj_t coffee_uart_display_rotation_request(mp_obj_t rotation_object) {
    int16_t rotation;
    if (!coffee_display_ui_integer(rotation_object, 0, 3, &rotation)) {
        mp_raise_ValueError(MP_ERROR_TEXT("display rotation must be from 0 to 3"));
    }
    return coffee_data_plane_display_rotation_request(
        (uint8_t)rotation) ? mp_const_true : mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_display_rotation_request_obj,
                                 coffee_uart_display_rotation_request);

static const char *display_capture_result_name(
    coffee_display_capture_result_t result) {
    switch (result) {
        case COFFEE_DISPLAY_CAPTURE_OK: return "ok";
        case COFFEE_DISPLAY_CAPTURE_INVALID_ID: return "invalid_id";
        case COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME: return "stale_runtime";
        case COFFEE_DISPLAY_CAPTURE_BUSY: return "busy";
        case COFFEE_DISPLAY_CAPTURE_NOT_FOUND: return "not_found";
        case COFFEE_DISPLAY_CAPTURE_ID_MISMATCH: return "capture_id_mismatch";
        case COFFEE_DISPLAY_CAPTURE_NOT_READY: return "not_ready";
        case COFFEE_DISPLAY_CAPTURE_INVALID_RANGE: return "invalid_range";
        case COFFEE_DISPLAY_CAPTURE_UNAVAILABLE: return "display_unavailable";
        default: return "display_capture_failed";
    }
}

static void copy_display_capture_id(char capture_id[COFFEE_DISPLAY_CAPTURE_ID_BYTES],
                                    mp_obj_t object) {
    size_t length = 0;
    const char *value = mp_obj_str_get_data(object, &length);
    if (length != COFFEE_DISPLAY_CAPTURE_ID_BYTES - 1) {
        mp_raise_ValueError(MP_ERROR_TEXT("capture_id must be 32 lowercase hex digits"));
    }
    for (size_t i = 0; i < length; ++i) {
        if (!((value[i] >= '0' && value[i] <= '9') ||
              (value[i] >= 'a' && value[i] <= 'f'))) {
            mp_raise_ValueError(MP_ERROR_TEXT("capture_id must be 32 lowercase hex digits"));
        }
    }
    memcpy(capture_id, value, length);
    capture_id[length] = '\0';
}

static mp_int_t display_capture_integer(mp_obj_t object, mp_int_t minimum,
                                        mp_int_t maximum, const char *message) {
    if (object == mp_const_true || object == mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("display capture range values must be integers"));
    }
    mp_int_t value = mp_obj_get_int(object);
    if (value < minimum || value > maximum) {
        mp_raise_ValueError(MP_ERROR_TEXT(message));
    }
    return value;
}

static mp_obj_t display_capture_error(coffee_display_capture_result_t result) {
    mp_obj_t response = mp_obj_new_dict(0);
    const char *name = display_capture_result_name(result);
    dict_store(response, MP_QSTR_result_error, mp_obj_new_str(name, strlen(name)));
    return response;
}

static mp_obj_t display_capture_status_object(
    const coffee_display_capture_status_t *status) {
    const char *state = status->state == 1 || status->state == 2 ? "pending" :
        status->state == 3 ? "ready" : status->state == 4 ? "failed" :
        "unavailable";
    mp_obj_t response = mp_obj_new_dict(0);
    dict_store(response, MP_QSTR_capture_id,
        mp_obj_new_str(status->capture_id, strlen(status->capture_id)));
    dict_store(response, MP_QSTR_state, mp_obj_new_str(state, strlen(state)));
    dict_store(response, MP_QSTR_error, status->error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(status->error, strlen(status->error)));
    dict_store(response, MP_QSTR_width, mp_obj_new_int_from_uint(status->width));
    dict_store(response, MP_QSTR_height, mp_obj_new_int_from_uint(status->height));
    dict_store(response, MP_QSTR_rotation, mp_obj_new_int(status->rotation));
    dict_store(response, MP_QSTR_display_geometry_generation,
        mp_obj_new_int_from_uint(status->display_geometry_generation));
    dict_store(response, MP_QSTR_pixel_format, mp_obj_new_str("rgb888", 6));
    dict_store(response, MP_QSTR_stride_bytes,
        mp_obj_new_int_from_uint(status->stride_bytes));
    dict_store(response, MP_QSTR_byte_count,
        mp_obj_new_int_from_uint(status->byte_count));
    dict_store(response, MP_QSTR_presented_generation,
        mp_obj_new_int_from_uint(status->presented_generation));
    dict_store(response, MP_QSTR_presented_at_us,
        mp_obj_new_int_from_ull(status->presented_at_us));
    dict_store(response, MP_QSTR_captured_at_us,
        mp_obj_new_int_from_ull(status->captured_at_us));
    dict_store(response, MP_QSTR_display_awake,
        status->display_awake ? mp_const_true : mp_const_false);
    return response;
}

static mp_obj_t coffee_uart_display_capture_request(size_t n_args,
                                                     const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "display_capture_request expects capture_id and expected_runtime"));
    }
    char capture_id[COFFEE_DISPLAY_CAPTURE_ID_BYTES];
    char expected_runtime[65];
    copy_display_capture_id(capture_id, args[0]);
    copy_text_arg(expected_runtime, sizeof(expected_runtime), args[1], false);
    coffee_display_capture_status_t status = {0};
    coffee_display_capture_result_t result =
        coffee_data_plane_display_capture_request(
            capture_id, expected_runtime, &status);
    return result == COFFEE_DISPLAY_CAPTURE_OK ?
        display_capture_status_object(&status) : display_capture_error(result);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_display_capture_request_obj, 2, 2,
    coffee_uart_display_capture_request);

static mp_obj_t coffee_uart_display_capture_status(size_t n_args,
                                                    const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "display_capture_status expects capture_id and expected_runtime"));
    }
    char capture_id[COFFEE_DISPLAY_CAPTURE_ID_BYTES];
    char expected_runtime[65];
    copy_display_capture_id(capture_id, args[0]);
    copy_text_arg(expected_runtime, sizeof(expected_runtime), args[1], false);
    coffee_display_capture_status_t status = {0};
    coffee_display_capture_result_t result =
        coffee_data_plane_display_capture_status(
            capture_id, expected_runtime, &status);
    return result == COFFEE_DISPLAY_CAPTURE_OK ?
        display_capture_status_object(&status) : display_capture_error(result);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_display_capture_status_obj, 2, 2,
    coffee_uart_display_capture_status);

static mp_obj_t coffee_uart_display_capture_read(size_t n_args,
                                                  const mp_obj_t *args) {
    if (n_args != 4) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "display_capture_read expects capture_id, expected_runtime, offset, and length"));
    }
    char capture_id[COFFEE_DISPLAY_CAPTURE_ID_BYTES];
    char expected_runtime[65];
    copy_display_capture_id(capture_id, args[0]);
    copy_text_arg(expected_runtime, sizeof(expected_runtime), args[1], false);
    mp_int_t offset = display_capture_integer(
        args[2], 0, COFFEE_DISPLAY_CAPTURE_BYTES,
        "display capture offset is out of range");
    mp_int_t length = display_capture_integer(
        args[3], 1, COFFEE_DISPLAY_CAPTURE_READ_MAX,
        "display capture length must be from 1 to 4096 bytes");
    uint8_t *buffer = m_new(uint8_t, length);
    coffee_display_capture_status_t status = {0};
    coffee_display_capture_result_t result =
        coffee_data_plane_display_capture_read(
            capture_id, expected_runtime, (uint32_t)offset,
            (uint16_t)length, buffer, &status);
    if (result != COFFEE_DISPLAY_CAPTURE_OK) {
        m_del(uint8_t, buffer, length);
        return display_capture_error(result);
    }
    mp_obj_t response = display_capture_status_object(&status);
    dict_store(response, MP_QSTR_offset, mp_obj_new_int(offset));
    dict_store(response, MP_QSTR_length, mp_obj_new_int(length));
    dict_store(response, MP_QSTR_bytes, mp_obj_new_bytes(buffer, length));
    m_del(uint8_t, buffer, length);
    return response;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_display_capture_read_obj, 4, 4,
    coffee_uart_display_capture_read);

static mp_obj_t coffee_uart_display_capture_release(size_t n_args,
                                                     const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "display_capture_release expects capture_id and expected_runtime"));
    }
    char capture_id[COFFEE_DISPLAY_CAPTURE_ID_BYTES];
    char expected_runtime[65];
    copy_display_capture_id(capture_id, args[0]);
    copy_text_arg(expected_runtime, sizeof(expected_runtime), args[1], false);
    coffee_display_capture_result_t result =
        coffee_data_plane_display_capture_release(capture_id, expected_runtime);
    if (result != COFFEE_DISPLAY_CAPTURE_OK) return display_capture_error(result);
    mp_obj_t response = mp_obj_new_dict(0);
    dict_store(response, MP_QSTR_capture_id,
        mp_obj_new_str(capture_id, strlen(capture_id)));
    dict_store(response, MP_QSTR_released, mp_const_true);
    return response;
}
