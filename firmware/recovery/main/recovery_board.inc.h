// Platform operations for the CoreS3 shared LCD and SD bus.
extern const char *coffee_recovery_mount(uint64_t *started_us);

i2c_master_bus_handle_t coffee_board_bus(void) {
    i2c_master_bus_config_t bus_config = {};
    bus_config.i2c_port = I2C_NUM_1;
    bus_config.sda_io_num = GPIO_NUM_12;
    bus_config.scl_io_num = GPIO_NUM_11;
    bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_config.glitch_ignore_cnt = 7;
    bus_config.intr_priority = 1;
    bus_config.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t handle = NULL;
    return i2c_new_master_bus(&bus_config, &handle) == ESP_OK ? handle : NULL;
}

i2c_master_dev_handle_t coffee_board_device(i2c_master_bus_handle_t bus,
                                             uint8_t address) {
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t device = NULL;
    return i2c_master_bus_add_device(bus, &config, &device) == ESP_OK ? device : NULL;
}

bool coffee_board_read(i2c_master_dev_handle_t device,
                       uint8_t reg, uint8_t *value) {
    return i2c_master_transmit_receive(device, &reg, 1, value, 1, 100) == ESP_OK;
}

bool coffee_board_write(i2c_master_dev_handle_t device,
                        uint8_t reg, uint8_t value) {
    uint8_t bytes[2] = {reg, value};
    return i2c_master_transmit(device, bytes, sizeof(bytes), 100) == ESP_OK;
}

bool coffee_board_latch(void) { return gpio_set_level(GPIO_NUM_3, 1) == ESP_OK; }
bool coffee_board_released(void) { return gpio_get_level(GPIO_NUM_3) == 1; }

bool coffee_board_configure(void) {
    gpio_config_t config = {};
    config.pin_bit_mask = 1ULL << GPIO_NUM_3;
    config.mode = GPIO_MODE_INPUT_OUTPUT;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    config.intr_type = GPIO_INTR_DISABLE;
    return gpio_config(&config) == ESP_OK;
}
