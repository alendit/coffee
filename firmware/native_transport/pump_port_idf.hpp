#pragma once

#include "pump_port.hpp"
#include "pump_strength_protocol.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"

// These calls are synchronous (no transaction queue and no application ISR).
// The IDF owns its internal interrupt and synchronization machinery.
extern "C" inline void *coffee_bus_create(void *) {
    i2c_master_bus_config_t config = {};
    config.i2c_port = I2C_NUM_0;
    config.sda_io_num = static_cast<gpio_num_t>(COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO);
    config.scl_io_num = static_cast<gpio_num_t>(COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO);
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    config.intr_priority = 1;
    config.flags.enable_internal_pullup = false;
    i2c_master_bus_handle_t bus = nullptr;
    return i2c_new_master_bus(&config, &bus) == ESP_OK ? bus : nullptr;
}

extern "C" inline void *coffee_bus_attach(void *bus, bool adc) {
    i2c_device_config_t config = {};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = adc ? COFFEE_PRESSURE_ADC_ADDRESS : COFFEE_PUMP_I2C_ADDRESS;
    config.scl_speed_hz = 100000U;
    i2c_master_dev_handle_t device = nullptr;
    return i2c_master_bus_add_device(static_cast<i2c_master_bus_handle_t>(bus),
        &config, &device) == ESP_OK ? device : nullptr;
}

extern "C" inline int32_t coffee_bus_remove(void *device) {
    return i2c_master_bus_rm_device(static_cast<i2c_master_dev_handle_t>(device));
}

extern "C" inline int32_t coffee_bus_destroy(void *bus) {
    return i2c_del_master_bus(static_cast<i2c_master_bus_handle_t>(bus));
}

extern "C" inline int32_t coffee_bus_reset_pins(void *) {
    const esp_err_t tx = gpio_reset_pin(GPIO_NUM_1);
    return tx == ESP_OK ? gpio_reset_pin(GPIO_NUM_2) : tx;
}

extern "C" inline int32_t coffee_bus_read(void *device, uint8_t reg, uint8_t *value) {
    return i2c_master_transmit_receive(static_cast<i2c_master_dev_handle_t>(device),
        &reg, 1, value, 1, 200);
}

extern "C" inline int32_t coffee_bus_write(void *device, uint8_t reg, uint8_t value) {
    const uint8_t bytes[2] = {reg, value};
    return i2c_master_transmit(static_cast<i2c_master_dev_handle_t>(device),
        bytes, sizeof(bytes), 200);
}

extern "C" inline int32_t coffee_bus_probe(void *bus, uint16_t address) {
    return i2c_master_probe(static_cast<i2c_master_bus_handle_t>(bus), address, 200);
}

constexpr coffee_port_driver_t pump_port_driver() {
    return {
        coffee_bus_create, coffee_bus_attach, coffee_bus_remove, coffee_bus_destroy,
        coffee_bus_reset_pins, coffee_bus_read, coffee_bus_write, coffee_bus_probe,
        ESP_ERR_INVALID_STATE,
    };
}
