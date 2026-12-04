#include "recovery_platform.h"

#define AW9523_ADDRESS 0x58u
#define AW9523_ID_REGISTER 0x10u
#define AW9523_ID_VALUE 0x23u
#define AW9523_P1_OUTPUT_REGISTER 0x03u
#define AW9523_P1_CONFIG_REGISTER 0x05u
#define AW9523_BOOST_ENABLE_BIT 0x80u

#define AXP2101_ADDRESS 0x34u
#define AXP2101_ID_REGISTER 0x03u
#define AXP2101_ID_VALUE 0x4Au
#define AXP2101_LDO_ENABLE_REGISTER 0x90u
#define AXP2101_ALDO4_ENABLE_BIT 0x08u
#define AXP2101_ALDO4_VOLTAGE_REGISTER 0x95u
#define AXP2101_ALDO4_VOLTAGE_MASK 0x1Fu
#define AXP2101_ALDO4_3V3_VALUE 0x1Cu

static bool read_register(const coffee_recovery_register_io_t *io,
                          uint8_t address, uint8_t reg, uint8_t *value) {
    return io->read_register(io->context, address, reg, value);
}

static bool write_if_changed(const coffee_recovery_register_io_t *io,
                             uint8_t address, uint8_t reg,
                             uint8_t previous, uint8_t desired) {
    return previous == desired ||
        io->write_register(io->context, address, reg, desired);
}

coffee_recovery_power_result_t coffee_recovery_enable_core_s3_sd_power(
    const coffee_recovery_register_io_t *io) {
    if (io == 0 || io->read_register == 0 || io->write_register == 0) {
        return COFFEE_RECOVERY_POWER_INVALID_IO;
    }

    uint8_t aw_id = 0;
    if (!read_register(io, AW9523_ADDRESS, AW9523_ID_REGISTER, &aw_id)) {
        return COFFEE_RECOVERY_POWER_AW9523_READ;
    }
    if (aw_id != AW9523_ID_VALUE) return COFFEE_RECOVERY_POWER_AW9523_ID;

    uint8_t axp_id = 0;
    if (!read_register(io, AXP2101_ADDRESS, AXP2101_ID_REGISTER, &axp_id)) {
        return COFFEE_RECOVERY_POWER_AXP2101_READ;
    }
    if (axp_id != AXP2101_ID_VALUE) return COFFEE_RECOVERY_POWER_AXP2101_ID;

    uint8_t aw_output = 0, aw_config = 0;
    uint8_t axp_voltage = 0, axp_enable = 0;
    if (!read_register(io, AW9523_ADDRESS, AW9523_P1_OUTPUT_REGISTER,
                       &aw_output) ||
        !read_register(io, AW9523_ADDRESS, AW9523_P1_CONFIG_REGISTER,
                       &aw_config) ||
        !read_register(io, AXP2101_ADDRESS, AXP2101_ALDO4_VOLTAGE_REGISTER,
                       &axp_voltage) ||
        !read_register(io, AXP2101_ADDRESS, AXP2101_LDO_ENABLE_REGISTER,
                       &axp_enable)) {
        return COFFEE_RECOVERY_POWER_REGISTER_READ;
    }

    // Preload boost high before switching only P1.7 to output. Preserve every
    // other AW9523 output and direction bit.
    const uint8_t next_aw_output = aw_output | AW9523_BOOST_ENABLE_BIT;
    const uint8_t next_aw_config = aw_config & (uint8_t)~AW9523_BOOST_ENABLE_BIT;
    const uint8_t next_axp_voltage =
        (axp_voltage & (uint8_t)~AXP2101_ALDO4_VOLTAGE_MASK) |
        AXP2101_ALDO4_3V3_VALUE;
    const uint8_t next_axp_enable = axp_enable | AXP2101_ALDO4_ENABLE_BIT;

    if (!write_if_changed(io, AW9523_ADDRESS, AW9523_P1_OUTPUT_REGISTER,
                          aw_output, next_aw_output) ||
        !write_if_changed(io, AW9523_ADDRESS, AW9523_P1_CONFIG_REGISTER,
                          aw_config, next_aw_config) ||
        !write_if_changed(io, AXP2101_ADDRESS, AXP2101_ALDO4_VOLTAGE_REGISTER,
                          axp_voltage, next_axp_voltage) ||
        !write_if_changed(io, AXP2101_ADDRESS, AXP2101_LDO_ENABLE_REGISTER,
                          axp_enable, next_axp_enable)) {
        return COFFEE_RECOVERY_POWER_REGISTER_WRITE;
    }

    uint8_t actual = 0;
    if (!read_register(io, AW9523_ADDRESS, AW9523_P1_OUTPUT_REGISTER, &actual) ||
        actual != next_aw_output ||
        !read_register(io, AW9523_ADDRESS, AW9523_P1_CONFIG_REGISTER, &actual) ||
        actual != next_aw_config ||
        !read_register(io, AXP2101_ADDRESS, AXP2101_ALDO4_VOLTAGE_REGISTER,
                       &actual) || actual != next_axp_voltage ||
        !read_register(io, AXP2101_ADDRESS, AXP2101_LDO_ENABLE_REGISTER,
                       &actual) || actual != next_axp_enable) {
        return COFFEE_RECOVERY_POWER_READBACK;
    }
    return COFFEE_RECOVERY_POWER_OK;
}

const char *coffee_recovery_power_error_name(
    coffee_recovery_power_result_t result) {
    switch (result) {
        case COFFEE_RECOVERY_POWER_OK: return "ready";
        case COFFEE_RECOVERY_POWER_INVALID_IO: return "invalid I2C operations";
        case COFFEE_RECOVERY_POWER_AW9523_READ: return "AW9523 probe I2C failed";
        case COFFEE_RECOVERY_POWER_AW9523_ID: return "AW9523 identity mismatch";
        case COFFEE_RECOVERY_POWER_AXP2101_READ: return "AXP2101 probe I2C failed";
        case COFFEE_RECOVERY_POWER_AXP2101_ID: return "AXP2101 identity mismatch";
        case COFFEE_RECOVERY_POWER_REGISTER_READ: return "SD rail register read failed";
        case COFFEE_RECOVERY_POWER_REGISTER_WRITE: return "SD rail register write failed";
        case COFFEE_RECOVERY_POWER_READBACK: return "SD rail readback mismatch";
        default: return "unknown SD rail setup error";
    }
}

bool coffee_recovery_progress_due(uint32_t processed_bytes,
                                  uint32_t *next_yield_bytes) {
    if (next_yield_bytes == 0 || *next_yield_bytes == 0 ||
        processed_bytes < *next_yield_bytes) {
        return false;
    }
    uint64_t steps =
        ((uint64_t)processed_bytes - *next_yield_bytes) /
        COFFEE_RECOVERY_YIELD_INTERVAL_BYTES + 1u;
    uint64_t next = (uint64_t)*next_yield_bytes +
        steps * COFFEE_RECOVERY_YIELD_INTERVAL_BYTES;
    *next_yield_bytes = next > UINT32_MAX ? 0u : (uint32_t)next;
    return true;
}
