#pragma once
#include "gpio.h"
#include <cstddef>

enum { I2C_NUM_0, I2C_CLK_SRC_DEFAULT, I2C_ADDR_BIT_LEN_7 };
struct i2c_master_bus_config_t {
    int i2c_port, clk_source, glitch_ignore_cnt, intr_priority;
    gpio_num_t sda_io_num, scl_io_num;
    struct { bool enable_internal_pullup; } flags;
};
struct i2c_device_config_t { int dev_addr_length, device_address, scl_speed_hz; };
struct FakeI2cBus { bool live; };
struct FakeI2cDevice { bool live, fail_attach, fail_remove; };
using i2c_master_bus_handle_t = FakeI2cBus *;
using i2c_master_dev_handle_t = FakeI2cDevice *;
inline FakeI2cBus expected_bus;
inline FakeI2cDevice expected_device, adc_device;
inline bool fail_create, fail_delete;
inline unsigned creates;

inline esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c, FakeI2cBus **out) {
    assert(!expected_bus.live && c->i2c_port == I2C_NUM_0);
    assert(c->sda_io_num == GPIO_NUM_2 && c->scl_io_num == GPIO_NUM_1);
    assert(!c->flags.enable_internal_pullup && c->intr_priority == 1);
    ++creates;
    if (fail_create) return -1;
    expected_bus.live = true;
    *out = &expected_bus;
    return ESP_OK;
}

inline esp_err_t i2c_master_bus_add_device(FakeI2cBus *bus,
        const i2c_device_config_t *c, FakeI2cDevice **out) {
    assert(bus == &expected_bus && bus->live && c->scl_speed_hz == 100000);
    assert(c->device_address == 0x50 || (c->device_address == 0x48 && expected_device.live));
    auto &device = c->device_address == 0x50 ? expected_device : adc_device;
    assert(!device.live);
    if (device.fail_attach) return -1;
    device.live = true;
    *out = &device;
    return ESP_OK;
}

inline esp_err_t i2c_master_bus_rm_device(FakeI2cDevice *device) {
    assert(device->live && expected_bus.live);
    if (device == &expected_device) assert(!adc_device.live);
    if (device->fail_remove) return -1;
    device->live = false;
    return ESP_OK;
}

inline esp_err_t i2c_del_master_bus(FakeI2cBus *bus) {
    assert(bus == &expected_bus && bus->live && !expected_device.live && !adc_device.live);
    if (fail_delete) return -1;
    bus->live = false;
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(FakeI2cDevice *, const uint8_t *, size_t, uint8_t *, size_t, int);
esp_err_t i2c_master_probe(FakeI2cBus *, uint16_t, int);
esp_err_t i2c_master_transmit(FakeI2cDevice *, const uint8_t *, size_t, int);
esp_err_t i2c_master_receive(FakeI2cDevice *, uint8_t *, size_t, int);
