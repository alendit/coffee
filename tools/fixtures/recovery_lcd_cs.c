/* On the shared CoreS3 SPI bus, a high output latch alone does not prove
 * the LCD has released the bus. GPIO input readback must confirm it. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum {
    ESP_OK, GPIO_MODE_INPUT, GPIO_MODE_OUTPUT, GPIO_MODE_INPUT_OUTPUT,
    GPIO_PULLUP_ENABLE, GPIO_PULLDOWN_DISABLE, GPIO_INTR_DISABLE
};
enum { GPIO_NUM_3 = 3, GPIO_NUM_4 = 4 };
enum { GPIO_NUM_11 = 11, GPIO_NUM_12 = 12, I2C_NUM_1 = 1, I2C_CLK_SRC_DEFAULT, I2C_ADDR_BIT_LEN_7 };
typedef struct {
    int i2c_port, sda_io_num, scl_io_num, clk_source, glitch_ignore_cnt, intr_priority;
    struct { bool enable_internal_pullup; } flags;
} i2c_master_bus_config_t;
typedef struct { int dev_addr_length, device_address, scl_speed_hz; } i2c_device_config_t;
typedef void *i2c_master_bus_handle_t;
typedef uint8_t *i2c_master_dev_handle_t;
static uint8_t bus_token;
static unsigned reads, writes, mounts, failed_read, failed_write, ignore_write;
static bool fail_bus, fail_mount;
static uint8_t fail_address, order[4];
static uint8_t aw9523[256] = {[0x10] = 0x23}, axp2101[256] = {[0x03] = 0x4a};
static int i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *bus) {
    if (config->i2c_port != I2C_NUM_1 || config->sda_io_num != 12 || config->scl_io_num != 11) return -1;
    if (fail_bus) return -1;
    *bus = &bus_token;
    return ESP_OK;
}
static int i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                     i2c_master_dev_handle_t *device) {
    if (bus != &bus_token || config->dev_addr_length != I2C_ADDR_BIT_LEN_7 ||
        config->device_address == fail_address || config->scl_speed_hz != 400000) return -1;
    if (config->device_address == 0x58) *device = aw9523;
    else if (config->device_address == 0x34) *device = axp2101;
    else return -1;
    return ESP_OK;
}
static int i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *reg, size_t count,
                                       uint8_t *value, size_t length, int timeout) {
    assert(count == 1 && length == 1 && timeout == 100);
    if (++reads == failed_read) return -1;
    *value = device[*reg];
    return ESP_OK;
}
static int i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *message, size_t count, int timeout) {
    assert(count == 2 && timeout == 100 && writes < 4);
    order[writes++] = message[0];
    if (writes == failed_write) return -1;
    if (writes == ignore_write) return ESP_OK;
    device[message[0]] = message[1];
    return ESP_OK;
}
typedef struct {
    uint64_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
} gpio_config_t;
static bool latch, input_enabled, output_enabled, held_low;

static int gpio_set_level(int pin, int level) {
    assert(pin == GPIO_NUM_3);
    latch = level != 0;
    return ESP_OK;
}
static int gpio_config(const gpio_config_t *config) {
    assert(config->pin_bit_mask == (UINT64_C(1) << GPIO_NUM_3));
    input_enabled = config->mode == GPIO_MODE_INPUT || config->mode == GPIO_MODE_INPUT_OUTPUT;
    output_enabled = config->mode == GPIO_MODE_OUTPUT || config->mode == GPIO_MODE_INPUT_OUTPUT;
    /* Enabling a low output would select the LCD during initialization. */
    assert(!output_enabled || latch);
    return ESP_OK;
}
static int gpio_get_level(int pin) {
    assert(pin == GPIO_NUM_3);
    return input_enabled && output_enabled && latch && !held_low;
}

#include "recovery_board.inc.h"
extern const char *coffee_recovery_mount(uint64_t *start);

#ifndef COFFEE_BOOT_FIXTURE
uint64_t coffee_recover_clock(void) { return 53; }
uint32_t coffee_recover_phase(const char *phase) { assert(*phase); return 4096; }
void coffee_boot_save(uint32_t h, const char *phase, const char *err) {
    (void)h; (void)phase; (void)err;
    assert(0);
}
void coffee_boot_warning(const char *phase, uint32_t reserve) {
    (void)phase; (void)reserve;
    assert(0);
}
#endif
bool mount_sd(void **card) {
    assert(input_enabled && output_enabled && latch && !held_low);
    assert(aw9523[0x03] == 0x95 && aw9523[0x05] == 0x55);
    assert(axp2101[0x95] == 0xbc && axp2101[0x90] == 0x3d);
    *card = &bus_token;
    ++mounts;
    return !fail_mount;
}

static void reset(void) {
    aw9523[0x10] = 0x23;
    aw9523[0x03] = 0x15;
    aw9523[0x05] = 0xd5;
    axp2101[0x03] = 0x4a;
    axp2101[0x95] = 0xa5;
    axp2101[0x90] = 0x35;
    mounts = reads = writes = failed_read = failed_write = ignore_write = 0;
    fail_bus = fail_mount = held_low = input_enabled = output_enabled = latch = false;
    fail_address = 0;
}

#ifdef COFFEE_BOOT_FIXTURE
void reset_board(bool low) { reset(); held_low = low; }
unsigned board_mounts(void) { return mounts; }
#else
static void blocked(unsigned count) {
    uint64_t started = 0;
    assert(coffee_recovery_mount(&started) != NULL);
    assert(!started && !mounts && writes == count);
}

int main(void) {
    uint64_t started = 0;
    reset();
    assert(coffee_recovery_mount(&started) == NULL);
    assert(started == 53 && mounts == 1 && writes == 4 && reads == 10);
    assert(order[0] == 0x03 && order[1] == 0x05 && order[2] == 0x95 && order[3] == 0x90);
    writes = 0;
    assert(coffee_recovery_mount(&started) == NULL && !writes);

    reset(); fail_bus = true; blocked(0);
    reset(); fail_address = 0x58; blocked(0);
    reset(); fail_address = 0x34; blocked(0);
    reset(); aw9523[0x10] = 0; blocked(0);
    reset(); axp2101[0x03] = 0; blocked(0);
    for (unsigned i = 1; i <= 10; ++i) {
        reset(); failed_read = i; blocked(i <= 6 ? 0 : 4);
    }
    for (unsigned i = 1; i <= 4; ++i) {
        reset(); failed_write = i; blocked(i);
        reset(); ignore_write = i; blocked(4);
    }

    reset(); held_low = true; blocked(4);
    reset(); fail_mount = true; started = 0;
    assert(strcmp(coffee_recovery_mount(&started),
                  "SD card is absent or could not be mounted") == 0);
    assert(mounts == 1 && started == 53);
    return 0;
}
#endif
