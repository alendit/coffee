constexpr int kPumpStrengthTaskStackBytes = 3072;
constexpr int kPumpDimmerRxBufferBytes = static_cast<int>(
    COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(UART_HW_FIFO_LEN(UART_NUM_2)));
static_assert(kPumpDimmerRxBufferBytes > UART_HW_FIFO_LEN(UART_NUM_2),
              "UART RX ring must exceed the UART hardware FIFO length");
static_assert(UART_NUM_2 == COFFEE_PUMP_STRENGTH_UART_ID,
              "pump dimmer UART identity changed");

constexpr uint32_t kPumpUartResponseTimeoutMs = 200;
constexpr uint32_t kPumpUartCommandGapUs = 100000U;
constexpr uint32_t kPumpPowerI2cFrequencyHz = 100000U;
constexpr uint32_t kPressureI2cResponseTimeoutMs = 10U;
constexpr uint8_t kCoreS3Aw9523Address = 0x58U;
constexpr uint8_t kCoreS3Axp2101Address = 0x34U;

bool pump_strength_interface_change_safe();

void pump_power_diagnostics_sample(coffee_pump_link_status_t *link) {
    if (link == nullptr) return;
    link->power_diag_sampled_us = now_us();
    link->power_diag_valid_mask = 0;
    link->power_diag_error_mask = 0;

    uint8_t expander = 0;
    if (M5.In_I2C.readRegister(kCoreS3Aw9523Address, 0x02, &expander, 1,
                               kPumpPowerI2cFrequencyHz)) {
        link->power_diag_valid_mask |= COFFEE_PUMP_POWER_DIAG_BUS_EN_VALID;
        link->power_bus_en_latch = (expander & 0x02U) != 0;
    } else {
        link->power_diag_error_mask |= COFFEE_PUMP_POWER_DIAG_BUS_EN_ERROR;
    }

    uint8_t axp_status = 0;
    if (M5.In_I2C.readRegister(kCoreS3Axp2101Address, 0x00, &axp_status, 1,
                               kPumpPowerI2cFrequencyHz)) {
        link->power_diag_valid_mask |=
            COFFEE_PUMP_POWER_DIAG_BATTERY_VBUS_VALID;
        link->power_battery_present = (axp_status & 0x08U) != 0;
        link->power_vbus_present = (axp_status & 0x20U) != 0;
    } else {
        link->power_diag_error_mask |=
            COFFEE_PUMP_POWER_DIAG_BATTERY_VBUS_ERROR;
    }

    uint8_t ts[2] = {};
    if (M5.In_I2C.readRegister(kCoreS3Axp2101Address, 0x36, ts, sizeof(ts),
                               kPumpPowerI2cFrequencyHz)) {
        link->power_diag_valid_mask |= COFFEE_PUMP_POWER_DIAG_TS_VALID;
        link->power_ts_raw = static_cast<uint16_t>(
            ((ts[0] & 0x3fU) << 8) | ts[1]);
        link->power_ts_millivolts = link->power_ts_raw / 2U;
        if (link->power_ts_raw >= (0x3fffU - 32U))
            link->power_diag_error_mask |= COFFEE_PUMP_POWER_DIAG_TS_INVALID;
    } else {
        link->power_diag_error_mask |= COFFEE_PUMP_POWER_DIAG_TS_ERROR;
    }
}

void pump_link_publish(const coffee_pump_link_status_t &link) {
    portENTER_CRITICAL(&s_lock);
    s_pump_link_status = link;
    portEXIT_CRITICAL(&s_lock);
}

void pump_link_clear_stale_readback(coffee_pump_link_status_t *link) {
    if (link == nullptr) return;
    coffee_pump_link_error(link, nullptr);
    coffee_pump_link_i2c_clear_diagnostics(link);
    link->dimmer_level_valid = 0;
    link->dimmer_status_valid = 0;
    link->dimmer_error_valid = 0;
    if (link->interface_mode != COFFEE_PUMP_INTERFACE_I2C)
        link->dimmer_version_valid = 0;
    link->dimmer_calibration_valid = 0;
    link->dimmer_calibration_ready = 0;
}

void pump_interface_load_selection(coffee_pump_link_status_t *link) {
    if (link == nullptr) return;
    link->selected_interface_mode = COFFEE_PUMP_INTERFACE_UART;
    link->interface_selection_persisted = 0;
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open("coffee", NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) return;
    if (result != ESP_OK) {
        coffee_pump_link_error(link, "selection_read_failed");
        return;
    }
    uint8_t mode = 0;
    result = nvs_get_u8(handle, "pump_if", &mode);
    nvs_close(handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) return;
    if (result != ESP_OK) {
        coffee_pump_link_error(link, "selection_read_failed");
        return;
    }
    if (mode != COFFEE_PUMP_INTERFACE_UART &&
        mode != COFFEE_PUMP_INTERFACE_I2C) {
        coffee_pump_link_error(link, "invalid_stored_interface");
        return;
    }
    link->selected_interface_mode = mode;
    link->interface_selection_persisted = 1;
}

struct PumpDimmerIo {
    bool uart_installed = false;
    bool uart_ready = false;
    bool uart_protocol_error = false;
    bool i2c_ready = false;
    uint8_t configured_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
    i2c_master_bus_handle_t i2c_bus = nullptr;
    i2c_master_dev_handle_t i2c_device = nullptr;
    i2c_master_dev_handle_t pressure_device = nullptr;
    coffee_pump_link_status_t *link = nullptr;
    uint32_t mode_transition_prime_generation = 0;
    bool mode_switch_attempt_active = false;
    bool mode_switch_command_sent = false;
    uint64_t last_command_tx_us = 0;

    bool wait_command_gap() {
        if (last_command_tx_us == 0) return true;
        for (;;) {
            const uint64_t now = now_us();
            const uint64_t elapsed = now >= last_command_tx_us ?
                now - last_command_tx_us : 0;
            if (elapsed >= kPumpUartCommandGapUs) return true;
            const uint64_t remaining_us = kPumpUartCommandGapUs - elapsed;
            uint32_t wait_ms = static_cast<uint32_t>(
                (remaining_us + 999U) / 1000U);
            if (wait_ms == 0) wait_ms = 1;
            TickType_t ticks = pdMS_TO_TICKS(wait_ms);
            if (ticks == 0) ticks = 1;
            vTaskDelay(ticks);
        }
    }

    bool begin_uart() {
        if (uart_ready) return true;
        if (uart_installed) return false;
        if ((i2c_ready || i2c_bus != nullptr || i2c_device != nullptr) &&
            !end_i2c()) return false;
        uart_config_t config = {};
        config.baud_rate = COFFEE_PUMP_STRENGTH_UART_BAUD;
        config.data_bits = UART_DATA_8_BITS;
        config.parity = UART_PARITY_DISABLE;
        config.stop_bits = UART_STOP_BITS_1;
        config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        config.rx_flow_ctrl_thresh = 0;
        config.source_clk = UART_SCLK_DEFAULT;
        if (uart_param_config(UART_NUM_2, &config) != ESP_OK ||
            uart_driver_install(UART_NUM_2, kPumpDimmerRxBufferBytes, 0,
                                0, nullptr, 0) != ESP_OK) return false;
        uart_installed = true;
        // UART routing does not force GPIO drive mode. TX must actively drive
        // both levels and RX remains an input.
        if (gpio_set_direction(static_cast<gpio_num_t>(
                    COFFEE_PUMP_STRENGTH_UART_TX_GPIO), GPIO_MODE_OUTPUT) == ESP_OK &&
            gpio_set_direction(static_cast<gpio_num_t>(
                    COFFEE_PUMP_STRENGTH_UART_RX_GPIO), GPIO_MODE_INPUT) == ESP_OK &&
            uart_set_pin(UART_NUM_2, COFFEE_PUMP_STRENGTH_UART_TX_GPIO,
                         COFFEE_PUMP_STRENGTH_UART_RX_GPIO,
                         UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK) {
            uart_ready = true;
            configured_mode = COFFEE_PUMP_INTERFACE_UART;
            return true;
        }
        (void)end_uart();
        return false;
    }

    bool end_uart() {
        if (!uart_installed) {
            uart_ready = false;
            if (configured_mode == COFFEE_PUMP_INTERFACE_UART)
                configured_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
            return true;
        }
        (void)uart_flush_input(UART_NUM_2);
        if (uart_driver_delete(UART_NUM_2) != ESP_OK) return false;
        uart_installed = false;
        uart_ready = false;
        if (configured_mode == COFFEE_PUMP_INTERFACE_UART)
            configured_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
        return gpio_reset_pin(GPIO_NUM_1) == ESP_OK &&
               gpio_reset_pin(GPIO_NUM_2) == ESP_OK;
    }

    bool begin_i2c() {
        if (i2c_ready) return true;
        if (i2c_bus != nullptr || i2c_device != nullptr) return false;
        if (uart_installed && !end_uart()) return false;
        i2c_master_bus_config_t bus_config = {};
        bus_config.i2c_port = I2C_NUM_0;
        bus_config.sda_io_num = static_cast<gpio_num_t>(
            COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO);
        bus_config.scl_io_num = static_cast<gpio_num_t>(
            COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO);
        bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
        bus_config.glitch_ignore_cnt = 7;
        bus_config.intr_priority = 1;
        bus_config.flags.enable_internal_pullup = false;
        if (i2c_new_master_bus(&bus_config, &i2c_bus) != ESP_OK) {
            i2c_bus = nullptr;
            return false;
        }
        i2c_device_config_t device_config = {};
        device_config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        device_config.device_address = COFFEE_PUMP_I2C_ADDRESS;
        device_config.scl_speed_hz = 100000U;
        if (i2c_master_bus_add_device(i2c_bus, &device_config,
                                      &i2c_device) != ESP_OK) {
            i2c_device = nullptr;
            (void)i2c_del_master_bus(i2c_bus);
            i2c_bus = nullptr;
            return false;
        }
        i2c_device_config_t pressure_config = {};
        pressure_config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        pressure_config.device_address = COFFEE_PRESSURE_ADC_ADDRESS;
        pressure_config.scl_speed_hz = kPumpPowerI2cFrequencyHz;
        if (i2c_master_bus_add_device(i2c_bus, &pressure_config,
                                      &pressure_device) != ESP_OK) {
            // Pressure is optional to pump-interface startup. The acquisition
            // owner reports the fault without taking down DimmerLink.
            pressure_device = nullptr;
        }
        i2c_ready = true;
        configured_mode = COFFEE_PUMP_INTERFACE_I2C;
        return true;
    }

    bool end_i2c() {
        if (pressure_device != nullptr) {
            if (i2c_master_bus_rm_device(pressure_device) != ESP_OK) return false;
            pressure_device = nullptr;
        }
        if (i2c_device != nullptr) {
            if (i2c_master_bus_rm_device(i2c_device) != ESP_OK) return false;
            i2c_device = nullptr;
        }
        if (i2c_bus != nullptr) {
            if (i2c_del_master_bus(i2c_bus) != ESP_OK) return false;
            i2c_bus = nullptr;
        }
        i2c_ready = false;
        if (configured_mode == COFFEE_PUMP_INTERFACE_I2C)
            configured_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
        return gpio_reset_pin(GPIO_NUM_1) == ESP_OK &&
               gpio_reset_pin(GPIO_NUM_2) == ESP_OK;
    }

    bool begin_mode(uint8_t mode) {
        if (mode == COFFEE_PUMP_INTERFACE_UART) return begin_uart();
        if (mode == COFFEE_PUMP_INTERFACE_I2C) return begin_i2c();
        return false;
    }

    bool transport_ready() const { return uart_ready || i2c_ready; }

    bool interface_change_current() {
        if (mode_transition_prime_generation == 0 ||
            !coffee_uart_startup_prime_current(
                mode_transition_prime_generation)) return false;
        bool current = false;
        portENTER_CRITICAL(&s_lock);
        current = coffee_pump_strength_interface_current(&s_pump_strength) &&
            s_brew_observations.shot_idle_locked(s_status);
        portEXIT_CRITICAL(&s_lock);
        return current && pump_strength_interface_change_safe();
    }

    bool begin_interface_switch() {
        if (!interface_change_current()) return false;
        bool started = false;
        portENTER_CRITICAL(&s_lock);
        if (s_brew_observations.shot_idle_locked(s_status))
            started = coffee_pump_strength_interface_begin_switch(
                &s_pump_strength);
        portEXIT_CRITICAL(&s_lock);
        return started;
    }

    bool uart_write(const uint8_t *bytes, size_t length) {
        if (!uart_ready || bytes == nullptr || length == 0) return false;
        if (mode_switch_attempt_active) {
            if (!interface_switch_committed()) return false;
            mode_switch_command_sent = true;
        }
        return uart_write_bytes(UART_NUM_2, bytes, length) ==
                static_cast<int>(length) &&
            uart_wait_tx_done(UART_NUM_2, pdMS_TO_TICKS(20)) == ESP_OK;
    }

    bool uart_exchange(const uint8_t *request, size_t request_length,
                       uint8_t payload_length, uint8_t *payload) {
        if (!uart_ready || request == nullptr || request_length == 0 ||
            payload_length > 1 ||
            (payload_length != 0 && payload == nullptr) ||
            uart_flush_input(UART_NUM_2) != ESP_OK ||
            !uart_write(request, request_length)) return false;
        last_command_tx_us = now_us();
        coffee_pump_strength_response_parser_t parser = {};
        coffee_pump_strength_response_parser_init(&parser, payload_length);
        const size_t read_limit = COFFEE_PUMP_STRENGTH_RX_SCAN_MAX + payload_length;
        const uint64_t deadline = now_us() +
            static_cast<uint64_t>(kPumpUartResponseTimeoutMs) * 1000U;
        for (size_t i = 0; i < read_limit; ++i) {
            const uint64_t now = now_us();
            if (now >= deadline) return false;
            const uint64_t remaining_ms = (deadline - now + 999U) / 1000U;
            const TickType_t timeout = pdMS_TO_TICKS(remaining_ms == 0 ?
                1U : static_cast<uint32_t>(remaining_ms));
            uint8_t byte = 0;
            if (uart_read_bytes(UART_NUM_2, &byte, 1, timeout) != 1)
                return false;
            const int parsed = coffee_pump_strength_response_parser_feed(
                &parser, byte, payload);
            if (parsed < 0) return false;
            if (parsed > 0) return true;
        }
        return false;
    }

    bool uart_write_command(const uint8_t *request, size_t request_length) {
        if (!uart_ready || request == nullptr || request_length == 0 ||
            !uart_write(request, request_length))
            return false;
        last_command_tx_us = now_us();
        return true;
    }

    bool uart_read_level(uint8_t *level) {
        uint8_t request[3] = {};
        uint8_t payload[1] = {};
        uint8_t response[2] = {0x00U, 0x00U};
        uart_protocol_error = false;
        if (!coffee_pump_strength_encode_get(request) ||
            !uart_exchange(request, sizeof(request), 1, payload)) return false;
        response[1] = payload[0];
        if (!coffee_pump_strength_decode_level(response, sizeof(response),
                                                level)) {
            uart_protocol_error = true;
            return false;
        }
        return true;
    }

    bool uart_read_frequency(uint8_t *frequency_hz) {
        uint8_t request[2] = {};
        uint8_t payload[1] = {};
        uint8_t response[2] = {0x00U, 0x00U};
        uart_protocol_error = false;
        if (!coffee_pump_strength_encode_frequency(request) ||
            !uart_exchange(request, sizeof(request), 1, payload)) return false;
        response[1] = payload[0];
        if (!coffee_pump_strength_decode_frequency(response, sizeof(response),
                                                    frequency_hz)) {
            uart_protocol_error = true;
            return false;
        }
        return true;
    }

    bool uart_write_level(uint32_t percent) {
        uint8_t command[4] = {};
        return coffee_pump_strength_encode_set(percent, command) &&
            uart_exchange(command, sizeof(command), 0, nullptr);
    }

    int32_t i2c_read_register_result(uint8_t reg, uint8_t *value) {
        if (value == nullptr)
            return static_cast<int32_t>(ESP_ERR_INVALID_ARG);
        if (!i2c_ready || i2c_device == nullptr)
            return static_cast<int32_t>(ESP_ERR_INVALID_STATE);
        if (reg == COFFEE_PUMP_I2C_REGISTER_STATUS && link != nullptr) {
            link->i2c_status_discarded_valid = 0;
            link->i2c_status_authoritative_valid = 0;
        }
        uint8_t discarded = 0;
        const esp_err_t discarded_result = i2c_master_transmit_receive(
            i2c_device, &reg, 1, &discarded, 1, 200);
        last_command_tx_us = now_us();
        if (discarded_result != ESP_OK)
            return static_cast<int32_t>(discarded_result);
        if (reg == COFFEE_PUMP_I2C_REGISTER_STATUS && link != nullptr) {
            link->i2c_status_discarded_valid = 1;
            link->i2c_status_discarded = discarded;
        }
        const esp_err_t result = i2c_master_transmit_receive(
            i2c_device, &reg, 1, value, 1, 200);
        last_command_tx_us = now_us();
        if (result == ESP_OK &&
            reg == COFFEE_PUMP_I2C_REGISTER_STATUS && link != nullptr) {
            link->i2c_status_authoritative_valid = 1;
            link->i2c_status_authoritative = *value;
        }
        return static_cast<int32_t>(result);
    }

    bool i2c_read_register(uint8_t reg, uint8_t *value) {
        return i2c_read_register_result(reg, value) == ESP_OK;
    }

    int32_t i2c_probe_address_result(uint16_t address) {
        if (!i2c_ready || i2c_bus == nullptr)
            return static_cast<int32_t>(ESP_ERR_INVALID_STATE);
        const esp_err_t result = i2c_master_probe(i2c_bus, address, 200);
        last_command_tx_us = now_us();
        return static_cast<int32_t>(result);
    }

    bool i2c_write_register(uint8_t reg, uint8_t value) {
        if (!i2c_ready || i2c_device == nullptr) return false;
        if (mode_switch_attempt_active && !interface_switch_committed())
            return false;
        const uint8_t bytes[2] = {reg, value};
        if (mode_switch_attempt_active) mode_switch_command_sent = true;
        const esp_err_t result = i2c_master_transmit(
            i2c_device, bytes, sizeof(bytes), 200);
        last_command_tx_us = now_us();
        return result == ESP_OK;
    }

    bool pressure_start_conversion() {
        if (!i2c_ready || i2c_bus == nullptr || pressure_device == nullptr)
            return false;
        const uint8_t configuration = 0x9cU; // one shot, 15 SPS, PGA x1
        return i2c_master_transmit(pressure_device, &configuration, 1,
            kPressureI2cResponseTimeoutMs) == ESP_OK;
    }

    coffee_pressure_io_result_t pressure_read_conversion(uint8_t output[3]) {
        if (!i2c_ready || i2c_bus == nullptr || pressure_device == nullptr ||
            output == nullptr) return COFFEE_PRESSURE_IO_ERROR;
        return i2c_master_receive(pressure_device, output, 3,
            kPressureI2cResponseTimeoutMs) == ESP_OK ?
                COFFEE_PRESSURE_IO_OK : COFFEE_PRESSURE_IO_ERROR;
    }

    bool read_level(uint8_t *level) {
        if (link == nullptr) return false;
        if (configured_mode == COFFEE_PUMP_INTERFACE_I2C)
            return coffee_pump_link_i2c_read_level(*this, link, level);
        return uart_read_level(level);
    }

    bool read_frequency(uint8_t *frequency_hz) {
        if (link == nullptr) return false;
        if (configured_mode == COFFEE_PUMP_INTERFACE_I2C)
            return coffee_pump_link_i2c_read_frequency(
                *this, link, frequency_hz);
        return uart_read_frequency(frequency_hz);
    }

    bool write_level(uint32_t percent) {
        if (configured_mode == COFFEE_PUMP_INTERFACE_I2C)
            return link != nullptr && coffee_pump_link_i2c_write_level(
                *this, link, percent);
        return uart_write_level(percent);
    }

    bool set_level(uint32_t percent) { return write_level(percent); }

    bool uart_switch_to_i2c() {
        mode_switch_command_sent = false;
        if (!interface_switch_committed()) return false;
        mode_switch_attempt_active = true;
        const uint8_t command[] = {0x02U, 0x5bU};
        const bool acknowledged =
            uart_exchange(command, sizeof(command), 0, nullptr);
        mode_switch_attempt_active = false;
        return acknowledged;
    }

    bool i2c_switch_to_uart() {
        mode_switch_command_sent = false;
        if (!interface_switch_committed()) return false;
        mode_switch_attempt_active = true;
        const bool acknowledged = i2c_write_register(
            COFFEE_PUMP_I2C_REGISTER_COMMAND,
            COFFEE_PUMP_I2C_COMMAND_SWITCH_UART);
        mode_switch_attempt_active = false;
        return acknowledged;
    }

    bool mode_switch_was_sent() const { return mode_switch_command_sent; }

    bool interface_switch_committed() {
        if (mode_transition_prime_generation == 0) return false;
        if (!coffee_uart_startup_prime_current(
                mode_transition_prime_generation)) return false;
        bool issued = false;
        portENTER_CRITICAL(&s_lock);
        issued = s_pump_strength.interface_request_active &&
            s_pump_strength.interface_switch_issued &&
            !s_pump_strength.interface_request_cancelled &&
            !s_pump_strength.shot_active &&
            s_brew_observations.shot_idle_locked(s_status);
        portEXIT_CRITICAL(&s_lock);
        /* Final linearization check before queuing the mode command. The shot
         * callback shares s_lock; after this point a sent command is reconciled
         * by probing both interfaces, without another mode command. */
        return issued && coffee_uart_startup_prime_current(
            mode_transition_prime_generation);
    }

    bool persist_mode(uint8_t mode) {
        if (mode != COFFEE_PUMP_INTERFACE_UART &&
            mode != COFFEE_PUMP_INTERFACE_I2C) return false;
        nvs_handle_t handle = 0;
        if (nvs_open("coffee", NVS_READWRITE, &handle) != ESP_OK)
            return false;
        esp_err_t result = nvs_set_u8(handle, "pump_if", mode);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
        if (result == ESP_OK && link != nullptr) {
            link->selected_interface_mode = mode;
            link->interface_selection_persisted = 1;
            pump_link_publish(*link);
        }
        return result == ESP_OK;
    }
};

bool pump_strength_boot_probe(PumpDimmerIo &io,
                             coffee_pump_link_status_t *link) {
    return link != nullptr && coffee_pump_link_boot_probe_selected(
        io, link->selected_interface_mode, link);
}

bool pump_strength_i2c_probe(PumpDimmerIo &io,
                             coffee_pump_link_status_t *link) {
    return coffee_pump_link_i2c_probe(io, link);
}

bool pump_strength_apply_interface_request(
    PumpDimmerIo &io, uint8_t mode, coffee_pump_link_status_t *link) {
    return coffee_pump_link_select_interface(io, mode, link);
}

bool pump_dimmer_read_level(PumpDimmerIo &io, uint8_t *level) {
    return io.read_level(level);
}

bool pump_dimmer_read_frequency(PumpDimmerIo &io, uint8_t *frequency_hz) {
    return io.read_frequency(frequency_hz);
}

bool pump_dimmer_write_level(PumpDimmerIo &io, uint32_t percent) {
    return io.write_level(percent);
}

void pump_dimmer_connected(PumpDimmerIo &io,
                           coffee_pump_link_status_t *link) {
    if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C)
        coffee_pump_link_i2c_connected(link);
    else
        coffee_pump_link_uart_connected(link);
}

void pump_dimmer_failure(PumpDimmerIo &io,
                         coffee_pump_link_status_t *link,
                         const char *error) {
    if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C) {
        link->interface_connected = 0;
        if (link->interface_error[0] == '\0')
            coffee_pump_link_error(link, error);
    } else {
        coffee_pump_link_uart_failure(link, false, error);
    }
}

bool pump_strength_record_set_ack(uint32_t percent) {
    bool recorded;
    portENTER_CRITICAL(&s_lock);
    recorded = coffee_pump_strength_record_set_ack(&s_pump_strength, percent);
    portEXIT_CRITICAL(&s_lock);
    return recorded;
}

void pump_strength_failure(const char *error) {
    portENTER_CRITICAL(&s_lock);
    coffee_pump_strength_failure(&s_pump_strength, error);
    portEXIT_CRITICAL(&s_lock);
}

struct PumpDimmerTransport {
    PumpDimmerIo &io;
    coffee_pump_link_status_t *link;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    uint64_t sent_us = 0;
    uint32_t generation = 0;
    uint8_t shot_active = 0;
    uint8_t debug_command_reserved = 0;
    uint8_t sent_percent = 0;

    bool wait_command_gap() {
        return io.wait_command_gap();
    }
    bool latest_target(uint8_t *percent) {
        if (percent == nullptr) return false;
        bool shot_active = false;
        char shot_id[COFFEE_SHOT_ID_BYTES] = {};
        uint32_t generation = 0;
        portENTER_CRITICAL(&s_lock);
        const bool available = coffee_pump_strength_target_snapshot(
            &s_pump_strength, percent, &shot_active, shot_id);
        generation = s_pump_strength.desired_generation;
        portEXIT_CRITICAL(&s_lock);
        if (available) {
            coffee_text_copy(this->shot_id, sizeof(this->shot_id), shot_id);
            this->generation = generation;
            this->shot_active = shot_active ? 1U : 0U;
            if (this->shot_active)
                this->debug_command_reserved =
                    flow_debug_capture_command_reserve(this->shot_id) ? 1U : 0U;
        }
        return available;
    }
    bool set_level(uint32_t percent) {
        sent_us = now_us();
        sent_percent = static_cast<uint8_t>(percent);
        if (!pump_dimmer_write_level(io, percent)) {
            if (io.configured_mode != COFFEE_PUMP_INTERFACE_I2C ||
                link->interface_error[0] == '\0')
                pump_dimmer_failure(io, link, "set_no_ack");
            return false;
        }
        pump_dimmer_connected(io, link);
        return true;
    }
    void record_set_ack(uint32_t percent) {
        (void)pump_strength_record_set_ack(percent);
        if (!shot_active || shot_id[0] == '\0' ||
            !debug_command_reserved) return;
        coffee_pump_flow_debug_command_t record = {};
        record.desired_generation = generation;
        record.sent_us = sent_us;
        record.acknowledged_us = now_us();
        record.finished_us = record.acknowledged_us;
        record.percent = static_cast<uint8_t>(percent);
        record.result = COFFEE_PUMP_FLOW_DEBUG_COMMAND_ACK;
        record.interface_mode = link->selected_interface_mode;
        flow_debug_capture_command(&record, shot_id);
        debug_command_reserved = 0;
    }
};

constexpr uint32_t kPumpStartupPrimeSetupUs = 1000000U;
constexpr uint32_t kPumpStartupPrimeOnUs = 3000000U;
constexpr uint32_t kPumpStartupPrimeRetryUs = 10000000U;

bool pump_strength_startup_gate_ready();

struct PumpDimmerStartupTransport {
    PumpDimmerIo &io;
    coffee_pump_link_status_t *link;
    uint32_t generation;
    const char *error = nullptr;

    bool prime_current() {
        return coffee_uart_startup_prime_current(generation);
    }
    bool startup_current() {
        return prime_current() && pump_strength_startup_gate_ready();
    }
    bool wait_command_gap() {
        if (!startup_current()) return false;
        if (!io.wait_command_gap()) return false;
        return startup_current();
    }
    bool wait_owned_command_gap() {
        if (!prime_current()) return false;
        if (!io.wait_command_gap()) return false;
        return prime_current();
    }
    uint64_t now_us() const {
        return static_cast<uint64_t>(esp_timer_get_time());
    }
    void wait_us(uint32_t duration_us) {
        uint32_t wait_ms = (duration_us + 999U) / 1000U;
        TickType_t ticks = pdMS_TO_TICKS(wait_ms);
        if (ticks == 0) ticks = 1;
        vTaskDelay(ticks);
    }
    bool set_level(uint32_t percent) {
        link->dimmer_level_valid = 0;
        if (!pump_dimmer_write_level(io, percent)) {
            error = io.configured_mode == COFFEE_PUMP_INTERFACE_I2C &&
                    link->interface_error[0] != '\0' ?
                link->interface_error : "set_no_ack";
            if (io.configured_mode != COFFEE_PUMP_INTERFACE_I2C)
                coffee_pump_link_uart_failure(link, false, error);
            return false;
        }
        pump_dimmer_connected(io, link);
        error = nullptr;
        return true;
    }
    bool post_calibration_zero_set_required() const {
        return io.configured_mode == COFFEE_PUMP_INTERFACE_I2C;
    }
    bool start_pump() {
        if (!coffee_uart_startup_prime_start(generation,
                                              kPumpStartupPrimeOnUs)) {
            error = "prime_start_failed";
            return false;
        }
        error = nullptr;
        return true;
    }
    bool reset() {
        if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C) {
            if (!coffee_pump_link_i2c_recalibrate(io, link)) {
                error = link->interface_error[0] == '\0' ?
                    "i2c_recalibrate_no_ack" : link->interface_error;
                return false;
            }
            error = nullptr;
            return true;
        }
        const uint8_t command[] = {0x02U, 0x58U};
        if (!io.uart_write_command(command, sizeof(command))) {
            error = "reset_write_failed";
            coffee_pump_link_uart_failure(link, false, error);
            return false;
        }
        error = nullptr;
        return true;
    }
    bool read_frequency(uint8_t *frequency_hz) {
        if (pump_dimmer_read_frequency(io, frequency_hz)) {
            pump_dimmer_connected(io, link);
            error = nullptr;
            return true;
        }
        if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C) {
            error = link->interface_error[0] == '\0' ?
                "frequency_no_ack" : link->interface_error;
        } else {
            error = io.uart_protocol_error ? "invalid_frequency_reply" :
                                             "frequency_no_ack";
            coffee_pump_link_uart_failure(link, io.uart_protocol_error,
                                          error);
        }
        return false;
    }
    void invalid_frequency(uint8_t) {
        error = "implausible_frequency";
        if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C)
            coffee_pump_link_error(link, error);
        else
            coffee_pump_link_uart_failure(link, true, error);
    }
    bool read_level(uint8_t *level) {
        if (!pump_dimmer_read_level(io, level)) {
            link->dimmer_level_valid = 0;
            if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C) {
                error = link->interface_error[0] == '\0' ?
                    "get_no_ack" : link->interface_error;
            } else {
                error = io.uart_protocol_error ? "invalid_dimmer_level" :
                                                 "get_no_ack";
                coffee_pump_link_uart_failure(link,
                    io.uart_protocol_error, error);
            }
            return false;
        }
        if (io.configured_mode != COFFEE_PUMP_INTERFACE_I2C)
            (void)coffee_pump_link_uart_level(link, *level);
        error = nullptr;
        return true;
    }
    const char *last_error() const {
        return error == nullptr ? "frequency_no_ack" : error;
    }
};

bool pump_strength_startup_gate_ready() {
    BrewObservationPumpGate observations = {};
    bool idle_control_active = false;
    bool active_override = false;
    bool reset_pending = false;
    portENTER_CRITICAL(&s_lock);
    observations = s_brew_observations.pump_gate_locked(s_status);
    observations.shot_active = observations.shot_active ||
        s_pump_strength.shot_active != 0;
    idle_control_active = s_pump_strength.idle_request_valid != 0 ||
        s_pump_strength.idle_apply_pending != 0 ||
        s_pump_strength.interface_request_pending != 0 ||
        s_pump_strength.interface_request_active != 0;
    active_override = s_pump_strength.active_override != 0;
    reset_pending = s_pump_strength.reset_once != 0;
    portEXIT_CRITICAL(&s_lock);
    return coffee_brew_startup_prime_safe(&observations.input, now_us(),
        observations.shot_active,
        idle_control_active, active_override, reset_pending);
}

bool pump_strength_interface_change_safe() {
    BrewObservationPumpGate observations = {};
    bool idle_control_active = false;
    bool active_override = false;
    bool reset_pending = false;
    portENTER_CRITICAL(&s_lock);
    observations = s_brew_observations.pump_gate_locked(s_status);
    observations.shot_active = observations.shot_active ||
        s_pump_strength.shot_active != 0;
    idle_control_active = s_pump_strength.idle_request_valid != 0 ||
        s_pump_strength.idle_apply_pending != 0;
    active_override = s_pump_strength.active_override != 0;
    reset_pending = s_pump_strength.reset_once != 0;
    portEXIT_CRITICAL(&s_lock);
    return coffee_brew_startup_prime_safe(&observations.input, now_us(),
        observations.shot_active,
        idle_control_active, active_override, reset_pending);
}

void pump_strength_startup_publish(uint8_t state, bool frequency_valid,
                                   uint8_t frequency_hz, bool level_valid,
                                   uint8_t level_percent,
                                   const char *error) {
    portENTER_CRITICAL(&s_lock);
    coffee_pump_strength_startup_calibration_update(&s_pump_strength,
        state, frequency_valid, frequency_hz, level_valid, level_percent,
        error);
    portEXIT_CRITICAL(&s_lock);
}

TickType_t pump_strength_deadline_wait_ticks(uint64_t deadline_us) {
    const uint64_t now = now_us();
    if (now >= deadline_us) return 0;
    const uint64_t remaining_ms = (deadline_us - now + 999U) / 1000U;
    TickType_t ticks = pdMS_TO_TICKS(static_cast<uint32_t>(remaining_ms));
    return ticks == 0 ? 1 : ticks;
}

bool pump_pressure_start_conversion(void *context) {
    PumpDimmerIo *io = static_cast<PumpDimmerIo *>(context);
    return io != nullptr && io->pressure_start_conversion();
}

coffee_pressure_io_result_t pump_pressure_read_conversion(
    void *context, uint8_t output[3]) {
    PumpDimmerIo *io = static_cast<PumpDimmerIo *>(context);
    return io == nullptr ? COFFEE_PRESSURE_IO_ERROR :
        io->pressure_read_conversion(output);
}

void pump_strength_pressure_step(PumpDimmerIo &io,
                                coffee_pressure_acquisition_t *acquisition) {
    if (acquisition == nullptr) return;
    const coffee_pressure_io_t pressure_io = {
        &io, pump_pressure_start_conversion, pump_pressure_read_conversion};
    coffee_pressure_event_t event = {};
    coffee_pressure_status_t status = {};
    const bool bus_available = io.i2c_ready && io.i2c_bus != nullptr;
    const bool emitted = coffee_pressure_acquisition_step(acquisition,
        &pressure_io, bus_available, now_us(), &event, &status);
    portENTER_CRITICAL(&s_lock);
    s_pressure_status = status;
    portEXIT_CRITICAL(&s_lock);
    if (emitted) (void)coffee_data_plane_pressure_event(&event);
}

void pump_strength_wait_for_work(PumpDimmerIo &io,
    const coffee_pressure_acquisition_t *pressure, TickType_t requested) {
    TickType_t timeout = requested;
    if (io.i2c_ready && pressure != nullptr) {
        const uint64_t deadline =
            coffee_pressure_acquisition_next_wakeup_us(pressure);
        if (deadline != 0) {
            const TickType_t pressure_wait =
                pump_strength_deadline_wait_ticks(deadline);
            if (timeout == portMAX_DELAY || pressure_wait < timeout)
                timeout = pressure_wait;
        }
    }
    (void)ulTaskNotifyTake(pdTRUE, timeout);
}

void pump_strength_task(void *) {
    PumpDimmerIo io;
    coffee_pressure_acquisition_t pressure = {};
    coffee_pressure_acquisition_init(&pressure);
    coffee_pump_link_status_t link = {};
    io.link = &link;
    pump_power_diagnostics_sample(&link);
    pump_interface_load_selection(&link);
    pump_link_publish(link);
    char last_power_diagnostic_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    char last_startup_attempt_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES] = {};
    uint64_t startup_retry_at_us = 0;
    coffee_pump_strength_retry_state_t set_ack_retry = {};

    for (;;) {
        if (!io.transport_ready()) {
            (void)pump_strength_boot_probe(io, &link);
            if (!io.transport_ready()) {
                pump_strength_pressure_step(io, &pressure);
                portENTER_CRITICAL(&s_lock);
                coffee_pump_strength_worker_available(&s_pump_strength,
                    false, "interface_init");
                portEXIT_CRITICAL(&s_lock);
                pump_link_publish(link);
                pump_strength_wait_for_work(io, &pressure,
                    pdMS_TO_TICKS(kPumpStartupPrimeRetryUs / 1000U));
                continue;
            }
            portENTER_CRITICAL(&s_lock);
            coffee_pump_strength_worker_available(&s_pump_strength, true,
                link.interface_connected ? nullptr :
                    link.interface_error[0] == '\0' ?
                        "interface_unconfirmed" : link.interface_error);
            portEXIT_CRITICAL(&s_lock);
            pump_link_publish(link);
        }

        uint8_t requested_interface = COFFEE_PUMP_INTERFACE_UNKNOWN;
        int interface_request = 0;
        portENTER_CRITICAL(&s_lock);
        interface_request = coffee_pump_strength_interface_take(
            &s_pump_strength, &requested_interface);
        portEXIT_CRITICAL(&s_lock);
        if (interface_request < 0) {
            pump_link_clear_stale_readback(&link);
            link.interface_transition_pending = 0;
            coffee_pump_link_error(&link,
                                   "change_cancelled_by_shot");
            portENTER_CRITICAL(&s_lock);
            coffee_pump_strength_set_error(&s_pump_strength,
                "change_cancelled_by_shot");
            portEXIT_CRITICAL(&s_lock);
            pump_link_publish(link);
            continue;
        }
        if (interface_request > 0) {
            pump_link_clear_stale_readback(&link);
            link.interface_transition_pending = 1;
            pump_link_publish(link);
            const bool safe_to_change = pump_strength_interface_change_safe();
            uint32_t mode_fence_generation = 0;
            const bool fence_claimed = safe_to_change &&
                coffee_uart_startup_prime_claim(
                    kPumpStartupPrimeSetupUs, &mode_fence_generation);
            bool changed = false;
            if (fence_claimed) {
                io.mode_transition_prime_generation = mode_fence_generation;
                changed = pump_strength_apply_interface_request(
                    io, requested_interface, &link);
                io.mode_transition_prime_generation = 0;
                (void)coffee_uart_startup_prime_release(
                    mode_fence_generation, true);
            } else if (!safe_to_change) {
                coffee_pump_link_error(&link,
                                       "interface_change_requires_idle");
            } else {
                coffee_pump_link_error(&link, "interface_fence_busy");
            }
            link.interface_transition_pending = 0;
            portENTER_CRITICAL(&s_lock);
            coffee_pump_strength_interface_finish(&s_pump_strength);
            s_pump_strength.frequency_valid = 0;
            s_pump_strength.frequency_hz = 0;
            s_pump_strength.calibration_ready = 0;
            s_pump_strength.startup_calibration_state =
                changed ? COFFEE_PUMP_STARTUP_CALIBRATION_WAITING :
                          COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT;
            s_pump_strength.startup_calibration_valid = 0;
            s_pump_strength.startup_calibration_frequency_valid = 0;
            s_pump_strength.startup_calibration_frequency_hz = 0;
            s_pump_strength.startup_calibration_get_valid = 0;
            s_pump_strength.startup_calibration_get_percent = 0;
            coffee_pump_strength_set_error(&s_pump_strength,
                changed ? nullptr : link.interface_error);
            s_pump_strength.readiness = s_pump_strength.worker_available ?
                COFFEE_PUMP_STRENGTH_WAITING :
                COFFEE_PUMP_STRENGTH_UNAVAILABLE;
            portEXIT_CRITICAL(&s_lock);
            startup_retry_at_us = 0;
            coffee_pump_strength_retry_succeeded(&set_ack_retry);
            pump_link_publish(link);
            continue;
        }

        if (link.selected_interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
            (link.interface_mode == COFFEE_PUMP_INTERFACE_UNKNOWN ||
             (link.interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
              !coffee_pump_link_i2c_version_confirmed(&link)))) {
            (void)pump_strength_i2c_probe(io, &link);
            pump_link_publish(link);
        }

        uint8_t target = 0;
        bool shot_active = false;
        char expected_shot_id[COFFEE_SHOT_ID_BYTES] = {};
        bool set_ack_uncertain = false;
        bool recovery_pending = false;
        bool startup_calibrated = false;
        portENTER_CRITICAL(&s_lock);
        set_ack_uncertain = s_pump_strength.set_ack_uncertain != 0;
        if (set_ack_uncertain && !s_pump_strength.recovery_pending)
            s_pump_strength.recovery_pending = 1;
        recovery_pending = s_pump_strength.recovery_pending != 0;
        const bool has_target = coffee_pump_strength_target_snapshot(
            &s_pump_strength, &target, &shot_active, expected_shot_id);
        startup_calibrated =
            s_pump_strength.startup_calibration_valid != 0;
        portEXIT_CRITICAL(&s_lock);
        const uint64_t retry_wait_us =
            coffee_pump_strength_retry_wait_remaining_us(
                &set_ack_retry, now_us());
        if (!io.i2c_ready || !has_target)
            pump_strength_pressure_step(io, &pressure);
        if (set_ack_uncertain && recovery_pending && retry_wait_us != 0) {
            const TickType_t retry_wait = pump_strength_deadline_wait_ticks(
                set_ack_retry.next_retry_at_us);
            if (!has_target)
                pump_strength_wait_for_work(io, &pressure, retry_wait);
            else
                (void)ulTaskNotifyTake(pdTRUE, retry_wait);
            continue;
        }
        (void)target;
        if (link.interface_mode != COFFEE_PUMP_INTERFACE_UNKNOWN &&
            link.interface_mode != link.selected_interface_mode) {
            pump_strength_startup_publish(
                COFFEE_PUMP_STARTUP_CALIBRATION_DEFERRED,
                false, 0, false, 0, "interface_selection_mismatch");
            const TickType_t interface_wait =
                pdMS_TO_TICKS(kPumpStartupPrimeRetryUs / 1000U);
            if (!has_target)
                pump_strength_wait_for_work(io, &pressure, interface_wait);
            else
                (void)ulTaskNotifyTake(pdTRUE, interface_wait);
            continue;
        }
        if (!has_target) {
            if (startup_calibrated) {
                pump_strength_wait_for_work(io, &pressure, portMAX_DELAY);
                continue;
            }

            const uint64_t startup_now_us = now_us();
            const bool gate_ready = pump_strength_startup_gate_ready();
            if (!gate_ready) {
                pump_strength_startup_publish(
                    COFFEE_PUMP_STARTUP_CALIBRATION_DEFERRED,
                    false, 0, false, 0, "machine_not_idle_or_stale");
                const TickType_t timeout =
                    coffee_pump_strength_startup_retry_wait_required(
                        startup_retry_at_us, startup_now_us) ?
                    pump_strength_deadline_wait_ticks(startup_retry_at_us) :
                    portMAX_DELAY;
                pump_strength_wait_for_work(io, &pressure, timeout);
                continue;
            }
            if (startup_retry_at_us > startup_now_us) {
                pump_strength_startup_publish(
                    COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT,
                    false, 0, false, 0,
                    last_startup_attempt_error[0] == '\0' ?
                        "retry_interval" : last_startup_attempt_error);
                pump_strength_wait_for_work(io, &pressure,
                    pump_strength_deadline_wait_ticks(startup_retry_at_us));
                continue;
            }

            uint32_t prime_generation = 0;
            if (!coffee_uart_startup_prime_claim(
                    kPumpStartupPrimeSetupUs, &prime_generation)) {
                pump_strength_startup_publish(
                    COFFEE_PUMP_STARTUP_CALIBRATION_DEFERRED,
                    false, 0, false, 0, "control_owner_busy");
                pump_strength_wait_for_work(io, &pressure, portMAX_DELAY);
                continue;
            }

            last_startup_attempt_error[0] = '\0';
            pump_strength_startup_publish(
                COFFEE_PUMP_STARTUP_CALIBRATION_PRIMING,
                false, 0, false, 0, nullptr);
            PumpDimmerStartupTransport startup_transport = {
                io, &link, prime_generation};
            uint8_t startup_frequency_hz = 0;
            uint8_t startup_level_percent = 0;
            bool startup_frequency_valid = false;
            bool startup_level_valid = false;
            const char *startup_error = nullptr;
            const coffee_pump_strength_transaction_result_t startup_result =
                coffee_pump_strength_startup_calibration_attempt(
                    startup_transport, &startup_frequency_hz,
                    &startup_level_percent, &startup_frequency_valid,
                    &startup_level_valid, &startup_error);
            const bool startup_still_owned = startup_transport.prime_current();
            const bool startup_still_safe = startup_transport.startup_current();
            const coffee_pump_strength_transaction_result_t effective_startup_result =
                startup_result == COFFEE_PUMP_TRANSACTION_APPLIED &&
                    !startup_still_safe ?
                    COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED : startup_result;
            const bool startup_succeeded =
                effective_startup_result == COFFEE_PUMP_TRANSACTION_APPLIED;
            if (startup_succeeded) {
                last_startup_attempt_error[0] = '\0';
            } else {
                if (startup_error == nullptr) {
                    startup_error = effective_startup_result ==
                            COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED ?
                        "owner_preempted" : "calibration_failed";
                }
                coffee_text_copy(last_startup_attempt_error,
                    sizeof(last_startup_attempt_error), startup_error);
            }
            if (!startup_succeeded && startup_still_owned &&
                startup_transport.wait_owned_command_gap()) {
                (void)startup_transport.set_level(0);
            }
            (void)coffee_uart_startup_prime_release(prime_generation, true);
            if (startup_succeeded) {
                pump_dimmer_connected(io, &link);
                pump_strength_startup_publish(
                    COFFEE_PUMP_STARTUP_CALIBRATION_READY,
                    startup_frequency_valid, startup_frequency_hz,
                    startup_level_valid, startup_level_percent, nullptr);
                startup_retry_at_us = 0;
            } else {
                const uint8_t next_state = effective_startup_result ==
                        COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED ?
                    COFFEE_PUMP_STARTUP_CALIBRATION_DEFERRED :
                    COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT;
                pump_strength_startup_publish(next_state,
                    startup_frequency_valid, startup_frequency_hz,
                    startup_level_valid, startup_level_percent,
                    last_startup_attempt_error);
                startup_retry_at_us = effective_startup_result ==
                    COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED ? 0 :
                    now_us() + kPumpStartupPrimeRetryUs;
            }
            pump_link_publish(link);
            continue;
        }

        if (shot_active &&
            strcmp(last_power_diagnostic_shot_id, expected_shot_id) != 0) {
            coffee_text_copy(last_power_diagnostic_shot_id,
                sizeof(last_power_diagnostic_shot_id), expected_shot_id);
            pump_power_diagnostics_sample(&link);
            pump_link_publish(link);
        }

        io.uart_protocol_error = false;
        PumpDimmerTransport transport = {io, &link};
        coffee_text_copy(transport.shot_id, sizeof(transport.shot_id),
            expected_shot_id);
        transport.shot_active = shot_active ? 1U : 0U;
        const coffee_pump_strength_transaction_result_t applied =
            coffee_pump_strength_apply_target(transport);
        if (applied == COFFEE_PUMP_TRANSACTION_APPLIED) {
            coffee_pump_strength_retry_succeeded(&set_ack_retry);
            pump_dimmer_connected(io, &link);
            pump_link_publish(link);
            continue;
        }
        if (applied == COFFEE_PUMP_TRANSACTION_STALE) {
            if (transport.debug_command_reserved)
                flow_debug_capture_command_cancel(transport.shot_id);
            pump_link_publish(link);
            continue;
        }

        const char *transaction_error = "set_no_ack";
        pump_dimmer_failure(io, &link, transaction_error);
        pump_link_publish(link);
        pump_strength_failure(transaction_error);
        coffee_pump_strength_retry_failed(&set_ack_retry, now_us());
        if (transport.debug_command_reserved && transport.shot_active &&
            transport.shot_id[0] != '\0' &&
            transport.sent_us != 0U) {
            coffee_pump_flow_debug_command_t record = {};
            record.desired_generation = transport.generation;
            record.sent_us = transport.sent_us;
            record.retry_deadline_us = set_ack_retry.next_retry_at_us;
            record.finished_us = now_us();
            record.percent = transport.sent_percent;
            record.result = COFFEE_PUMP_FLOW_DEBUG_COMMAND_FAILED;
            record.interface_mode = link.selected_interface_mode;
            flow_debug_capture_command(&record, transport.shot_id);
            transport.debug_command_reserved = 0;
        } else if (transport.debug_command_reserved) {
            flow_debug_capture_command_cancel(transport.shot_id);
            transport.debug_command_reserved = 0;
        }
    }
}
