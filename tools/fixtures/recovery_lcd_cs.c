/* On the shared CoreS3 SPI bus, a high output latch alone does not prove
 * the LCD has released the bus. GPIO input readback must confirm it. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "recovery_platform.h"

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
typedef struct { i2c_master_bus_handle_t bus; i2c_master_dev_handle_t aw9523, axp2101; } sd_power_i2c_t;
static sd_power_i2c_t s_sd_power_i2c;
static uint8_t aw9523[256] = {[0x10] = 0x23}, axp2101[256] = {[0x03] = 0x4a};
static int i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *bus) {
    if (config->i2c_port != I2C_NUM_1 || config->sda_io_num != 12 || config->scl_io_num != 11) return -1;
    *bus = &s_sd_power_i2c;
    return ESP_OK;
}
static int i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                     i2c_master_dev_handle_t *device) {
    if (bus != &s_sd_power_i2c || config->dev_addr_length != I2C_ADDR_BIT_LEN_7) return -1;
    if (config->device_address == 0x58) *device = aw9523;
    else if (config->device_address == 0x34) *device = axp2101;
    else return -1;
    return ESP_OK;
}
static int i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *reg, size_t count,
                                       uint8_t *value, size_t length, int timeout) {
    assert(count == 1 && length == 1);
    *value = device[*reg];
    return ESP_OK;
}
static int i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *message, size_t count, int timeout) {
    assert(count == 2);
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

#include "lcd_cs.inc"

int main(void) {
    assert(enable_core_s3_sd_power() == NULL);
    assert((aw9523[0x03] & 0x80) && (axp2101[0x90] & 0x08));
    assert(deassert_shared_lcd_cs());
    assert(output_enabled && latch);
    held_low = true;
    assert(!deassert_shared_lcd_cs());
}
