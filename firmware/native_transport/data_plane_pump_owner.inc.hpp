constexpr int kPumpStrengthTaskStackBytes = 3072;
constexpr int kPumpDimmerRxBufferBytes = static_cast<int>(
    COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(UART_HW_FIFO_LEN(UART_NUM_2)));
static_assert(kPumpDimmerRxBufferBytes > UART_HW_FIFO_LEN(UART_NUM_2),
              "UART RX ring must exceed the UART hardware FIFO length");
static_assert(UART_NUM_2 == COFFEE_PUMP_STRENGTH_UART_ID,
              "pump dimmer UART identity changed");

constexpr uint32_t kPumpPowerI2cFrequencyHz = 100000U;
constexpr uint32_t kPressureI2cResponseTimeoutMs = 10U;
constexpr uint8_t kCoreS3Aw9523Address = 0x58U;
constexpr uint8_t kCoreS3Axp2101Address = 0x34U;

extern "C" void pump_power_sample(coffee_pump_power_t *sample) {
    if (M5.In_I2C.readRegister(kCoreS3Aw9523Address, 0x02, &sample->expander,
            1, kPumpPowerI2cFrequencyHz)) sample->flags |= COFFEE_PUMP_POWER_DIAG_BUS_EN_VALID;
    if (M5.In_I2C.readRegister(kCoreS3Axp2101Address, 0x00, &sample->battery,
            1, kPumpPowerI2cFrequencyHz)) sample->flags |= COFFEE_PUMP_POWER_DIAG_BATTERY_VBUS_VALID;
    if (M5.In_I2C.readRegister(kCoreS3Axp2101Address, 0x36, sample->ts,
            sizeof(sample->ts), kPumpPowerI2cFrequencyHz)) sample->flags |= COFFEE_PUMP_POWER_DIAG_TS_VALID;
}

extern "C" void pump_link_publish(const coffee_pump_link_status_t *link) {
    portENTER_CRITICAL(&s_lock);
    s_pump_link_status = *link;
    portEXIT_CRITICAL(&s_lock);
}

// UNKNOWN reads a preference. A missing key (-1) and a failed read (-2)
// are distinct. A write returns a boolean only after the NVS commit.
extern "C" int32_t pump_preference(uint8_t requested) {
    const bool load = requested == COFFEE_PUMP_INTERFACE_UNKNOWN;
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open("coffee", load ? NVS_READONLY : NVS_READWRITE, &handle);
    if (load) {
        uint8_t mode = 0;
        if (result == ESP_OK) {
            result = nvs_get_u8(handle, "pump_if", &mode);
            nvs_close(handle);
        }
        if (result == ESP_ERR_NVS_NOT_FOUND) return -1;
        return result == ESP_OK ? mode : -2;
    }
    if (result != ESP_OK) return 0;
    result = nvs_set_u8(handle, "pump_if", requested);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}

extern "C" int32_t pump_uart(uint8_t action, const uint8_t *bytes, uint32_t argument) {
    switch (action) {
    case COFFEE_DIMMER_INSTALL: {
        uart_config_t config = {};
        config.baud_rate = COFFEE_PUMP_STRENGTH_UART_BAUD;
        config.data_bits = UART_DATA_8_BITS;
        config.parity = UART_PARITY_DISABLE;
        config.stop_bits = UART_STOP_BITS_1;
        config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        config.rx_flow_ctrl_thresh = 0;
        config.source_clk = UART_SCLK_DEFAULT;
        return uart_param_config(UART_NUM_2, &config) == ESP_OK &&
            uart_driver_install(UART_NUM_2, kPumpDimmerRxBufferBytes,
                0, 0, nullptr, 0) == ESP_OK;
    }
    case COFFEE_DIMMER_ROUTE:
        // TX must actively drive both levels. RX remains an input.
        return gpio_set_direction(static_cast<gpio_num_t>(
                    COFFEE_PUMP_STRENGTH_UART_TX_GPIO), GPIO_MODE_OUTPUT) == ESP_OK &&
            gpio_set_direction(static_cast<gpio_num_t>(
                    COFFEE_PUMP_STRENGTH_UART_RX_GPIO), GPIO_MODE_INPUT) == ESP_OK &&
            uart_set_pin(UART_NUM_2, COFFEE_PUMP_STRENGTH_UART_TX_GPIO,
                         COFFEE_PUMP_STRENGTH_UART_RX_GPIO,
                         UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK;
    case COFFEE_DIMMER_FLUSH:
        return uart_flush_input(UART_NUM_2) == ESP_OK;
    case COFFEE_DIMMER_DELETE:
        return uart_driver_delete(UART_NUM_2) == ESP_OK;
    case COFFEE_DIMMER_TX:
        return argument > 0 && argument <= 4 &&
            uart_write_bytes(UART_NUM_2, bytes, argument) == static_cast<int>(argument) &&
            uart_wait_tx_done(UART_NUM_2, pdMS_TO_TICKS(20)) == ESP_OK;
    case COFFEE_DIMMER_RX: {
        uint8_t byte = 0;
        return uart_read_bytes(UART_NUM_2, &byte, 1, pdMS_TO_TICKS(argument)) == 1 ? byte : -1;
    }
    default:
        return -1;
    }
}

extern "C" coffee_pressure_io_result_t pump_pressure_start_conversion(void *context) {
    const uint8_t configuration = 0x9cU; // one shot, 15 SPS, PGA x1
    return i2c_master_transmit(static_cast<i2c_master_dev_handle_t>(context),
        &configuration, 1, kPressureI2cResponseTimeoutMs);
}

extern "C" coffee_pressure_io_result_t pump_pressure_read_conversion(
    void *context, uint8_t output[3]) {
    return i2c_master_receive(static_cast<i2c_master_dev_handle_t>(context),
        output, 3, kPressureI2cResponseTimeoutMs);
}

extern "C" void pump_pressure_publish(const coffee_pressure_status_t *status,
                           const coffee_pressure_event_t *event) {
    portENTER_CRITICAL(&s_lock);
    s_pressure_status = *status;
    portEXIT_CRITICAL(&s_lock);
    if (event != nullptr) (void)coffee_data_plane_pressure_event(event);
}

bool pump_gate(bool startup) {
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
        (startup && (s_pump_strength.interface_request_pending != 0 ||
                     s_pump_strength.interface_request_active != 0));
    active_override = s_pump_strength.active_override != 0;
    reset_pending = s_pump_strength.reset_once != 0;
    portEXIT_CRITICAL(&s_lock);
    return coffee_brew_startup_prime_safe(&observations.input, now_us(),
        observations.shot_active,
        idle_control_active, active_override, reset_pending);
}

TickType_t pump_timeout(uint64_t micros) {
    if (micros == UINT64_MAX) return portMAX_DELAY;
    if (micros == 0) return 0;
    // Keep pdMS_TO_TICKS multiplication representable on the 32-bit port.
    const uint64_t ms = micros / 1000U + (micros % 1000U != 0);
    const uint32_t limit = UINT32_MAX / configTICK_RATE_HZ;
    const TickType_t ticks = pdMS_TO_TICKS(static_cast<uint32_t>(ms < limit ? ms : limit));
    return ticks == 0 ? 1 : ticks;
}

extern "C" int32_t pump_exchange(uint8_t op, coffee_pump_turn_t *turn) {
    switch (op) {
    case COFFEE_DIMMER_CLOCK_DELAY:
        vTaskDelay(pump_timeout(turn->timeout_us));
        return 0;
    case COFFEE_DIMMER_WAIT:
        (void)ulTaskNotifyTake(pdTRUE, pump_timeout(turn->timeout_us));
        return 0;
    case COFFEE_DIMMER_STARTUP_GATE: return pump_gate(true);
    case COFFEE_DIMMER_SWITCH_GATE: return pump_gate(false);
    case COFFEE_DIMMER_CLAIM: return coffee_uart_startup_prime_claim(1000000U, &turn->generation);
    case COFFEE_DIMMER_OWNED: return coffee_uart_startup_prime_current(turn->generation);
    case COFFEE_DIMMER_START: return coffee_uart_startup_prime_start(turn->generation, 3000000U);
    case COFFEE_DIMMER_RELEASE: return coffee_uart_startup_prime_release(turn->generation, true);
    case COFFEE_DIMMER_RESERVE: return flow_debug_capture_command_reserve(turn->shot_id);
    case COFFEE_DIMMER_DEBUG:
        flow_debug_capture_command(&turn->receipt, turn->shot_id);
        return 0;
    case COFFEE_DIMMER_CANCEL:
        flow_debug_capture_command_cancel(turn->shot_id);
        return 0;
    default: break;
    }

    portENTER_CRITICAL(&s_lock);
    auto &state = s_pump_strength;
    int32_t result = 0;
    switch (op) {
    case COFFEE_DIMMER_TARGET: {
        if (state.set_ack_uncertain) state.recovery_pending = 1;
        turn->uncertain = state.set_ack_uncertain;
        turn->calibrated = state.startup_calibration_valid;
        bool active = false;
        result = coffee_pump_strength_target_snapshot(&state, &turn->receipt.percent,
            &active, turn->shot_id);
        turn->active = active;
        turn->receipt.desired_generation = state.desired_generation;
        break;
    }
    case COFFEE_DIMMER_TAKE:
        result = coffee_pump_strength_interface_take(&state, &turn->mode);
        break;
    case COFFEE_DIMMER_CURRENT:
        result = coffee_pump_strength_interface_current(&state) &&
            s_brew_observations.shot_idle_locked(s_status);
        break;
    case COFFEE_DIMMER_ISSUE:
        result = s_brew_observations.shot_idle_locked(s_status) &&
            coffee_pump_strength_interface_begin_switch(&state);
        break;
    case COFFEE_DIMMER_COMMITTED:
        result = state.interface_request_active && state.interface_switch_issued &&
            !state.interface_request_cancelled && !state.shot_active &&
            s_brew_observations.shot_idle_locked(s_status);
        break;
    case COFFEE_DIMMER_FINISH:
        coffee_pump_strength_interface_finish(&state);
        state.frequency_valid = state.frequency_hz = state.calibration_ready = 0;
        state.startup_calibration_state = turn->state ?
            COFFEE_PUMP_STARTUP_CALIBRATION_WAITING : COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT;
        state.startup_calibration_valid = 0;
        state.startup_calibration_frequency_valid = state.startup_calibration_frequency_hz = 0;
        state.startup_calibration_get_valid = state.startup_calibration_get_percent = 0;
        coffee_pump_strength_set_error(&state, turn->state ? nullptr : turn->error);
        state.readiness = state.worker_available ?
            COFFEE_PUMP_STRENGTH_WAITING : COFFEE_PUMP_STRENGTH_UNAVAILABLE;
        break;
    case COFFEE_DIMMER_CANCELLED: coffee_pump_strength_set_error(&state, turn->error); break;
    case COFFEE_DIMMER_AVAILABLE:
        coffee_pump_strength_worker_available(&state, turn->state != 0, turn->error);
        break;
    case COFFEE_DIMMER_ACK: coffee_pump_strength_record_set_ack(&state, turn->receipt.percent); break;
    case COFFEE_DIMMER_FAILED: coffee_pump_strength_failure(&state, "set_no_ack"); break;
    case COFFEE_DIMMER_STARTUP:
        coffee_pump_strength_startup_calibration_update(&state, turn->state,
            turn->frequency_valid, turn->frequency, turn->level_valid, turn->level, turn->error);
        break;
    }
    portEXIT_CRITICAL(&s_lock);
    return result;
}

extern "C" uint64_t pump_clock() { return now_us(); }

constexpr coffee_pump_driver_t s_port_driver = {
    pump_port_driver(), pump_pressure_start_conversion, pump_pressure_read_conversion,
    pump_pressure_publish, pump_clock, pump_uart, pump_preference, pump_power_sample,
    pump_link_publish, pump_exchange,
};
