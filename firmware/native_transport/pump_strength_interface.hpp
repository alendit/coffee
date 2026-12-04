#ifndef COFFEE_PUMP_STRENGTH_INTERFACE_HPP
#define COFFEE_PUMP_STRENGTH_INTERFACE_HPP

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "pump_strength_status.h"

static inline void coffee_pump_link_error(
    coffee_pump_link_status_t *status, const char *message) {
    if (status == nullptr) return;
    if (message == nullptr) {
        status->interface_error[0] = '\0';
        return;
    }
    size_t length = 0;
    while (message[length] != '\0' &&
           length + 1 < sizeof(status->interface_error)) ++length;
    memcpy(status->interface_error, message, length);
    status->interface_error[length] = '\0';
}

static inline void coffee_pump_link_i2c_clear_diagnostics(
    coffee_pump_link_status_t *status) {
    if (status == nullptr) return;
    status->i2c_version_transfer_result_valid = 0;
    status->i2c_version_transfer_result = 0;
    status->i2c_address_probe_result_valid = 0;
    status->i2c_address_probe_result = 0;
    status->i2c_status_discarded_valid = 0;
    status->i2c_status_discarded = 0;
    status->i2c_status_authoritative_valid = 0;
    status->i2c_status_authoritative = 0;
    status->i2c_status_rejected_valid = 0;
    status->i2c_status_rejected = 0;
}

static inline void coffee_pump_link_uart_connected(
    coffee_pump_link_status_t *status) {
    if (status == nullptr) return;
    coffee_pump_link_i2c_clear_diagnostics(status);
    status->interface_mode = COFFEE_PUMP_INTERFACE_UART;
    status->interface_connected = 1;
    status->interface_migration_ack_uncertain = 0;
    coffee_pump_link_error(status, nullptr);
}

static inline void coffee_pump_link_uart_failure(
    coffee_pump_link_status_t *status, bool connected,
    const char *message) {
    if (status == nullptr) return;
    status->interface_connected = connected ? 1U : 0U;
    status->interface_migration_ack_uncertain = 0;
    /* Preserve the last successful GET; a failed GET invalidates it at the
     * read site, while a lost SET ACK makes output uncertain separately. */
    coffee_pump_link_error(status, message);
}

static inline void coffee_pump_link_uart_readback_unknown(
    coffee_pump_link_status_t *status) {
    if (status == nullptr) return;
    status->dimmer_level_valid = 0;
}

static inline bool coffee_pump_link_uart_level(
    coffee_pump_link_status_t *status, uint32_t level) {
    if (status == nullptr) return false;
    coffee_pump_link_uart_connected(status);
    if (level > 100U) {
        status->dimmer_level_valid = 0;
        coffee_pump_link_error(status, "invalid_dimmer_level");
        return false;
    }
    status->dimmer_level_valid = 1;
    status->dimmer_level_percent = static_cast<uint8_t>(level);
    return true;
}

/* A protocol-valid GET confirms UART. A missed reply leaves the UART driver
 * installed so the native owner can retry in its selected mode. */
template <typename Adapter>
static inline bool coffee_pump_link_boot_probe_uart(
    Adapter &adapter, coffee_pump_link_status_t *status) {
    if (status == nullptr) return false;
    status->interface_mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
    status->interface_connected = 0;
    status->interface_migration_ack_uncertain = 0;
    status->dimmer_status_valid = 0;
    status->dimmer_error_valid = 0;
    status->dimmer_version_valid = 0;
    status->dimmer_calibration_valid = 0;
    status->dimmer_level_valid = 0;
    coffee_pump_link_i2c_clear_diagnostics(status);
    coffee_pump_link_error(status, nullptr);
    if (!adapter.begin_uart()) {
        coffee_pump_link_error(status, "uart_init_failed");
        return false;
    }
    uint8_t level = 0;
    if (!adapter.wait_command_gap()) {
        coffee_pump_link_uart_failure(status, false, "command_gap_cancelled");
        return false;
    }
    if (!adapter.uart_read_level(&level)) {
        coffee_pump_link_uart_failure(status, false,
                                      "uart_get_no_fresh_reply");
        return false;
    }
    return coffee_pump_link_uart_level(status, level);
}

#endif
