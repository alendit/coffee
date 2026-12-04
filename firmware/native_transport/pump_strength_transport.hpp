#ifndef COFFEE_PUMP_STRENGTH_TRANSPORT_HPP
#define COFFEE_PUMP_STRENGTH_TRANSPORT_HPP

#include <stdint.h>

#include "pump_strength_interface.hpp"

#define COFFEE_PUMP_I2C_ADDRESS 0x50U
#define COFFEE_PUMP_I2C_REGISTER_STATUS 0x00U
#define COFFEE_PUMP_I2C_REGISTER_COMMAND 0x01U
#define COFFEE_PUMP_I2C_REGISTER_ERROR 0x02U
#define COFFEE_PUMP_I2C_REGISTER_VERSION 0x03U
#define COFFEE_PUMP_I2C_REGISTER_LEVEL 0x10U
#define COFFEE_PUMP_I2C_REGISTER_FREQUENCY 0x20U
#define COFFEE_PUMP_I2C_REGISTER_CALIBRATION 0x23U

#define COFFEE_PUMP_I2C_STATUS_READY 0x01U
#define COFFEE_PUMP_I2C_STATUS_ERROR 0x02U
#define COFFEE_PUMP_I2C_STATUS_RESERVED 0xfcU
#define COFFEE_PUMP_I2C_COMMAND_RECALIBRATE 0x02U
#define COFFEE_PUMP_I2C_COMMAND_SWITCH_UART 0x03U
#define COFFEE_PUMP_I2C_VERSION 0x01U

static inline bool coffee_pump_i2c_error_code_valid(uint8_t error) {
    return error == 0U || error == 0xf9U || error == 0xfcU ||
           error == 0xfdU || error == 0xfeU;
}

static inline bool coffee_pump_link_i2c_version_confirmed(
    const coffee_pump_link_status_t *link) {
    return link != nullptr && link->dimmer_version_valid &&
        link->dimmer_version == COFFEE_PUMP_I2C_VERSION;
}

static inline void coffee_pump_link_i2c_clear_registers(
    coffee_pump_link_status_t *link) {
    if (link == nullptr) return;
    coffee_pump_link_i2c_clear_diagnostics(link);
    link->dimmer_status_valid = 0;
    link->dimmer_error_valid = 0;
    link->dimmer_version_valid = 0;
    link->dimmer_calibration_valid = 0;
    link->dimmer_calibration_ready = 0;
    link->dimmer_level_valid = 0;
}

static inline void coffee_pump_link_i2c_clear_runtime_registers(
    coffee_pump_link_status_t *link) {
    if (link == nullptr) return;
    link->dimmer_status_valid = 0;
    link->dimmer_error_valid = 0;
    link->dimmer_calibration_valid = 0;
    link->dimmer_calibration_ready = 0;
    link->dimmer_level_valid = 0;
}

static inline void coffee_pump_link_i2c_connected(
    coffee_pump_link_status_t *link) {
    if (link == nullptr) return;
    link->interface_mode = COFFEE_PUMP_INTERFACE_I2C;
    link->interface_connected = 1;
    link->interface_migration_ack_uncertain = 0;
    coffee_pump_link_error(link, nullptr);
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_status(
    Adapter &adapter, coffee_pump_link_status_t *link, uint8_t *status_out) {
    if (link == nullptr || status_out == nullptr) return false;
    link->dimmer_status_valid = 0;
    link->i2c_status_discarded_valid = 0;
    link->i2c_status_authoritative_valid = 0;
    uint8_t status = 0;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_STATUS,
                                   &status)) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "i2c_status_no_ack");
        return false;
    }
    link->i2c_status_authoritative_valid = 1;
    link->i2c_status_authoritative = status;
    if ((status & COFFEE_PUMP_I2C_STATUS_RESERVED) != 0) {
        link->interface_connected = 0;
        link->i2c_status_rejected_valid = 1;
        link->i2c_status_rejected = status;
        coffee_pump_link_error(link, "invalid_i2c_status");
        return false;
    }
    link->dimmer_status_valid = 1;
    link->dimmer_status = status;
    *status_out = status;
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_error(
    Adapter &adapter, coffee_pump_link_status_t *link, uint8_t *error_out) {
    if (link == nullptr || error_out == nullptr) return false;
    link->dimmer_error_valid = 0;
    uint8_t error = 0;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_ERROR, &error)) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "i2c_error_no_ack");
        return false;
    }
    if (!coffee_pump_i2c_error_code_valid(error)) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "invalid_i2c_error");
        return false;
    }
    link->dimmer_error_valid = 1;
    link->dimmer_error_code = error;
    *error_out = error;
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_error_clear(
    Adapter &adapter, coffee_pump_link_status_t *link, uint8_t *status_out) {
    uint8_t status = 0;
    uint8_t error = 0;
    if (!coffee_pump_link_i2c_status(adapter, link, &status) ||
        !coffee_pump_link_i2c_error(adapter, link, &error)) return false;
    if ((status & COFFEE_PUMP_I2C_STATUS_ERROR) != 0 || error != 0U) {
        link->interface_connected = 1;
        coffee_pump_link_error(link, "dimmer_reported_error");
        return false;
    }
    if (status_out != nullptr) *status_out = status;
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_probe(
    Adapter &adapter, coffee_pump_link_status_t *link) {
    if (link == nullptr) return false;
    link->interface_connected = 0;
    coffee_pump_link_i2c_clear_registers(link);
    if (!adapter.begin_i2c()) {
        coffee_pump_link_error(link, "i2c_init_failed");
        return false;
    }

    uint8_t version = 0;
    const int32_t version_result = adapter.i2c_read_register_result(
        COFFEE_PUMP_I2C_REGISTER_VERSION, &version);
    link->i2c_version_transfer_result_valid = 1;
    link->i2c_version_transfer_result = version_result;
    if (version_result != 0) {
        link->i2c_address_probe_result =
            adapter.i2c_probe_address_result(COFFEE_PUMP_I2C_ADDRESS);
        link->i2c_address_probe_result_valid = 1;
        coffee_pump_link_error(link, "i2c_version_no_ack");
        return false;
    }
    if (version != COFFEE_PUMP_I2C_VERSION) {
        coffee_pump_link_error(link, "invalid_dimmer_version");
        return false;
    }
    link->dimmer_version_valid = 1;
    link->dimmer_version = version;

    uint8_t status = 0;
    uint8_t error = 0;
    uint8_t calibration = 0;
    uint8_t level = 0;
    if (!coffee_pump_link_i2c_status(adapter, link, &status) ||
        !coffee_pump_link_i2c_error(adapter, link, &error)) return false;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_CALIBRATION,
                                   &calibration)) {
        link->interface_connected = 0;
        link->dimmer_calibration_valid = 0;
        coffee_pump_link_error(link, "i2c_calibration_no_ack");
        return false;
    }
    if (calibration > 1U) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "invalid_i2c_calibration");
        return false;
    }
    link->dimmer_calibration_valid = 1;
    link->dimmer_calibration_ready = calibration;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_LEVEL, &level)) {
        link->interface_connected = 0;
        link->dimmer_level_valid = 0;
        coffee_pump_link_error(link, "i2c_level_no_ack");
        return false;
    }
    if (level > 100U) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "invalid_dimmer_level");
        return false;
    }

    coffee_pump_link_i2c_connected(link);
    link->dimmer_level_valid = 1;
    link->dimmer_level_percent = level;
    if ((status & COFFEE_PUMP_I2C_STATUS_ERROR) != 0 || error != 0U)
        coffee_pump_link_error(link, "dimmer_reported_error");
    else
        coffee_pump_link_error(link, nullptr);
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_read_level(
    Adapter &adapter, coffee_pump_link_status_t *link, uint8_t *level_out) {
    if (link == nullptr || level_out == nullptr) return false;
    if (!coffee_pump_link_i2c_version_confirmed(link)) {
        coffee_pump_link_error(link, "i2c_version_unconfirmed");
        return false;
    }
    uint8_t level = 0;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_LEVEL, &level)) {
        link->interface_connected = 0;
        link->dimmer_level_valid = 0;
        coffee_pump_link_error(link, "i2c_get_no_ack");
        return false;
    }
    if (level > 100U) {
        link->interface_connected = 0;
        link->dimmer_level_valid = 0;
        coffee_pump_link_error(link, "invalid_dimmer_level");
        return false;
    }
    coffee_pump_link_i2c_connected(link);
    link->dimmer_level_valid = 1;
    link->dimmer_level_percent = level;
    coffee_pump_link_error(link, nullptr);
    *level_out = level;
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_read_frequency(
    Adapter &adapter, coffee_pump_link_status_t *link,
    uint8_t *frequency_out) {
    if (link == nullptr || frequency_out == nullptr) return false;
    if (!coffee_pump_link_i2c_version_confirmed(link)) {
        coffee_pump_link_error(link, "i2c_version_unconfirmed");
        return false;
    }
    link->dimmer_calibration_valid = 0;
    link->dimmer_calibration_ready = 0;
    uint8_t status = 0;
    if (!coffee_pump_link_i2c_error_clear(adapter, link, &status)) return false;
    uint8_t calibration = 0;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_CALIBRATION,
                                   &calibration)) {
        link->interface_connected = 0;
        link->dimmer_calibration_valid = 0;
        link->dimmer_calibration_ready = 0;
        coffee_pump_link_error(link, "i2c_calibration_no_ack");
        return false;
    }
    if (calibration > 1U) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "invalid_i2c_calibration");
        return false;
    }
    link->dimmer_calibration_valid = 1;
    link->dimmer_calibration_ready = calibration;
    if (calibration == 0U) {
        coffee_pump_link_error(link, "calibration_in_progress");
        return false;
    }
    if ((status & COFFEE_PUMP_I2C_STATUS_READY) == 0U) {
        coffee_pump_link_error(link, "dimmer_not_ready");
        return false;
    }
    uint8_t frequency = 0;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_FREQUENCY,
                                   &frequency)) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "i2c_frequency_no_ack");
        return false;
    }
    if (frequency != 50U && frequency != 60U) {
        coffee_pump_link_error(link, "invalid_frequency_register");
        return false;
    }
    coffee_pump_link_i2c_connected(link);
    coffee_pump_link_error(link, nullptr);
    *frequency_out = frequency;
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_write_level(
    Adapter &adapter, coffee_pump_link_status_t *link, uint32_t percent) {
    if (link == nullptr) return false;
    if (percent > 100U) {
        coffee_pump_link_error(link, "invalid_dimmer_level");
        return false;
    }
    if (!coffee_pump_link_i2c_version_confirmed(link)) {
        coffee_pump_link_error(link, "i2c_version_unconfirmed");
        return false;
    }
    link->dimmer_level_valid = 0;
    if (!adapter.i2c_write_register(COFFEE_PUMP_I2C_REGISTER_LEVEL,
                                    static_cast<uint8_t>(percent))) {
        link->interface_connected = 0;
        coffee_pump_link_i2c_clear_runtime_registers(link);
        coffee_pump_link_error(link, "i2c_set_no_ack");
        return false;
    }

    uint8_t status = 0;
    uint8_t error = 0;
    if (!coffee_pump_link_i2c_status(adapter, link, &status) ||
        !coffee_pump_link_i2c_error(adapter, link, &error)) return false;
    if ((status & COFFEE_PUMP_I2C_STATUS_ERROR) != 0 || error != 0U) {
        link->interface_connected = 1;
        coffee_pump_link_error(link, "dimmer_reported_error");
        return false;
    }
    if (percent != 0U) {
        uint8_t calibration = 0;
        if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_CALIBRATION,
                                       &calibration)) {
            link->interface_connected = 0;
            link->dimmer_calibration_valid = 0;
            link->dimmer_calibration_ready = 0;
            coffee_pump_link_error(link, "i2c_calibration_no_ack");
            return false;
        }
        if (calibration > 1U) {
            link->interface_connected = 0;
            coffee_pump_link_error(link, "invalid_i2c_calibration");
            return false;
        }
        link->dimmer_calibration_valid = 1;
        link->dimmer_calibration_ready = calibration;
        if (calibration != 1U ||
            (status & COFFEE_PUMP_I2C_STATUS_READY) == 0U) {
            link->interface_connected = 1;
            coffee_pump_link_error(link, "dimmer_not_ready");
            return false;
        }
    }

    uint8_t level = 0;
    if (!adapter.i2c_read_register(COFFEE_PUMP_I2C_REGISTER_LEVEL, &level)) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "i2c_level_no_ack");
        return false;
    }
    /* SET acceptance and measured GET are separate; report any valid readback. */
    if (level > 100U) {
        link->interface_connected = 1;
        link->dimmer_level_valid = 0;
        coffee_pump_link_error(link, "invalid_dimmer_level");
        return false;
    }
    coffee_pump_link_i2c_connected(link);
    link->dimmer_level_valid = 1;
    link->dimmer_level_percent = level;
    coffee_pump_link_error(link, nullptr);
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_i2c_recalibrate(
    Adapter &adapter, coffee_pump_link_status_t *link) {
    if (link == nullptr) return false;
    if (!coffee_pump_link_i2c_version_confirmed(link)) {
        coffee_pump_link_error(link, "i2c_version_unconfirmed");
        return false;
    }
    if (!adapter.i2c_write_register(
            COFFEE_PUMP_I2C_REGISTER_COMMAND,
            COFFEE_PUMP_I2C_COMMAND_RECALIBRATE)) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, "i2c_recalibrate_no_ack");
        return false;
    }
    link->dimmer_calibration_valid = 0;
    link->dimmer_calibration_ready = 0;
    coffee_pump_link_error(link, nullptr);
    return true;
}

template <typename Adapter>
static inline bool coffee_pump_link_probe_mode(
    Adapter &adapter, uint8_t mode, coffee_pump_link_status_t *link) {
    if (link == nullptr) return false;
    if (mode == COFFEE_PUMP_INTERFACE_I2C)
        return coffee_pump_link_i2c_probe(adapter, link);
    if (mode != COFFEE_PUMP_INTERFACE_UART) return false;
    if (!adapter.begin_uart()) {
        coffee_pump_link_error(link, "uart_init_failed");
        return false;
    }
    uint8_t level = 0;
    if (!adapter.wait_command_gap() || !adapter.uart_read_level(&level)) {
        coffee_pump_link_uart_failure(link, false,
                                      "uart_get_no_fresh_reply");
        return false;
    }
    return coffee_pump_link_uart_level(link, level);
}

template <typename Adapter>
static inline bool coffee_pump_link_boot_probe_selected(
    Adapter &adapter, uint8_t selected_mode,
    coffee_pump_link_status_t *link) {
    if (link == nullptr) return false;
    if (selected_mode != COFFEE_PUMP_INTERFACE_UART &&
        selected_mode != COFFEE_PUMP_INTERFACE_I2C)
        selected_mode = COFFEE_PUMP_INTERFACE_UART;
    link->interface_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
    link->interface_connected = 0;
    link->interface_migration_ack_uncertain = 0;
    coffee_pump_link_i2c_clear_registers(link);
    coffee_pump_link_error(link, nullptr);
    if (coffee_pump_link_probe_mode(adapter, selected_mode, link)) return true;
    const uint8_t alternate = selected_mode == COFFEE_PUMP_INTERFACE_UART ?
        COFFEE_PUMP_INTERFACE_I2C : COFFEE_PUMP_INTERFACE_UART;
    if (coffee_pump_link_probe_mode(adapter, alternate, link)) return true;
    if (selected_mode == COFFEE_PUMP_INTERFACE_UART)
        (void)adapter.begin_uart();
    else
        (void)adapter.begin_i2c();
    link->interface_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
    link->interface_connected = 0;
    return false;
}

template <typename Adapter>
static inline bool coffee_pump_link_select_interface(
    Adapter &adapter, uint8_t selected_mode,
    coffee_pump_link_status_t *link) {
    if (link == nullptr ||
        (selected_mode != COFFEE_PUMP_INTERFACE_UART &&
         selected_mode != COFFEE_PUMP_INTERFACE_I2C)) return false;
    if (!adapter.interface_change_current()) {
        coffee_pump_link_error(link, "interface_change_preempted");
        return false;
    }
    if (!adapter.persist_mode(selected_mode)) {
        coffee_pump_link_error(link, "selection_persist_failed");
        return false;
    }
    link->selected_interface_mode = selected_mode;
    link->interface_selection_persisted = 1;

    if (!link->interface_connected ||
        link->interface_mode == COFFEE_PUMP_INTERFACE_UNKNOWN ||
        (link->interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
         !coffee_pump_link_i2c_version_confirmed(link))) {
        if (coffee_pump_link_probe_mode(adapter, selected_mode, link))
            return true;
        const uint8_t alternate =
            selected_mode == COFFEE_PUMP_INTERFACE_UART ?
                COFFEE_PUMP_INTERFACE_I2C : COFFEE_PUMP_INTERFACE_UART;
        (void)coffee_pump_link_probe_mode(adapter, alternate, link);
    }
    const uint8_t source_mode = link->interface_mode;
    if (source_mode == selected_mode && link->interface_connected) return true;
    if (source_mode == COFFEE_PUMP_INTERFACE_UNKNOWN ||
        !link->interface_connected) {
        if (selected_mode == COFFEE_PUMP_INTERFACE_UART)
            (void)adapter.begin_uart();
        else
            (void)adapter.begin_i2c();
        coffee_pump_link_error(link, "active_interface_unconfirmed");
        return false;
    }
    if (source_mode == COFFEE_PUMP_INTERFACE_I2C &&
        !coffee_pump_link_i2c_version_confirmed(link)) {
        if (selected_mode == COFFEE_PUMP_INTERFACE_UART)
            (void)adapter.begin_uart();
        else
            (void)adapter.begin_i2c();
        coffee_pump_link_error(link, "i2c_version_unconfirmed");
        return false;
    }
    if (!adapter.interface_change_current()) {
        coffee_pump_link_error(link, "interface_change_preempted");
        return false;
    }
    if (!adapter.wait_command_gap()) {
        coffee_pump_link_error(link, "interface_quiesce_failed");
        return false;
    }
    if (!adapter.interface_change_current()) {
        coffee_pump_link_error(link, "interface_change_preempted");
        return false;
    }
    if (!adapter.set_level(0U)) {
        coffee_pump_link_error(link, "interface_quiesce_failed");
        return false;
    }
    if (!adapter.interface_change_current()) {
        coffee_pump_link_error(link, "interface_change_preempted");
        return false;
    }
    if (!adapter.wait_command_gap()) {
        coffee_pump_link_error(link, "interface_switch_gap_failed");
        return false;
    }
    if (!adapter.begin_interface_switch()) {
        coffee_pump_link_error(link, "interface_change_preempted");
        return false;
    }

    link->interface_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
    link->interface_connected = 0;
    link->interface_migration_ack_uncertain = 0;
    coffee_pump_link_i2c_clear_registers(link);
    bool switch_ack = false;
    if (source_mode == COFFEE_PUMP_INTERFACE_UART)
        switch_ack = adapter.uart_switch_to_i2c();
    else
        switch_ack = adapter.i2c_switch_to_uart();
    if (!switch_ack && !adapter.mode_switch_was_sent()) {
        link->interface_migration_ack_uncertain = 0;
        if (coffee_pump_link_probe_mode(adapter, source_mode, link)) {
            coffee_pump_link_error(link, "interface_change_preempted");
            return false;
        }
        link->interface_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
        link->interface_connected = 0;
        coffee_pump_link_error(link, "interface_change_preempted");
        if (selected_mode == COFFEE_PUMP_INTERFACE_UART)
            (void)adapter.begin_uart();
        else
            (void)adapter.begin_i2c();
        return false;
    }
    if (!switch_ack) {
        link->interface_migration_ack_uncertain = 1;
        coffee_pump_link_error(link, "interface_switch_no_ack");
    }
    if (coffee_pump_link_probe_mode(adapter, selected_mode, link)) return true;
    if (coffee_pump_link_probe_mode(adapter, source_mode, link)) {
        coffee_pump_link_error(link, switch_ack ?
            "interface_target_probe_failed" : "interface_switch_no_ack");
        return false;
    }
    link->interface_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
    link->interface_connected = 0;
    link->interface_migration_ack_uncertain = switch_ack ? 0U : 1U;
    coffee_pump_link_error(link, switch_ack ?
        "interface_target_unconfirmed" : "interface_switch_unconfirmed");
    if (selected_mode == COFFEE_PUMP_INTERFACE_UART)
        (void)adapter.begin_uart();
    else
        (void)adapter.begin_i2c();
    return false;
}

#endif
