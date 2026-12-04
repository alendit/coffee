#ifndef COFFEE_RECOVERY_PLATFORM_H
#define COFFEE_RECOVERY_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

#define COFFEE_RECOVERY_YIELD_INTERVAL_BYTES (64u * 1024u)

typedef bool (*coffee_recovery_register_read_fn)(
    void *context, uint8_t address, uint8_t reg, uint8_t *value);
typedef bool (*coffee_recovery_register_write_fn)(
    void *context, uint8_t address, uint8_t reg, uint8_t value);

typedef struct {
    void *context;
    coffee_recovery_register_read_fn read_register;
    coffee_recovery_register_write_fn write_register;
} coffee_recovery_register_io_t;

typedef enum {
    COFFEE_RECOVERY_POWER_OK = 0,
    COFFEE_RECOVERY_POWER_INVALID_IO,
    COFFEE_RECOVERY_POWER_AW9523_READ,
    COFFEE_RECOVERY_POWER_AW9523_ID,
    COFFEE_RECOVERY_POWER_AXP2101_READ,
    COFFEE_RECOVERY_POWER_AXP2101_ID,
    COFFEE_RECOVERY_POWER_REGISTER_READ,
    COFFEE_RECOVERY_POWER_REGISTER_WRITE,
    COFFEE_RECOVERY_POWER_READBACK,
} coffee_recovery_power_result_t;

coffee_recovery_power_result_t coffee_recovery_enable_core_s3_sd_power(
    const coffee_recovery_register_io_t *io);
const char *coffee_recovery_power_error_name(
    coffee_recovery_power_result_t result);

// Returns true once when processed_bytes crosses the next 64 KiB boundary.
// next_yield_bytes starts at COFFEE_RECOVERY_YIELD_INTERVAL_BYTES.
bool coffee_recovery_progress_due(uint32_t processed_bytes,
                                  uint32_t *next_yield_bytes);

#endif
