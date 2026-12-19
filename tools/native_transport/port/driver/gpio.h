#pragma once
#include <cassert>
#include <cstdint>

using esp_err_t = int32_t;
constexpr esp_err_t ESP_OK = 0;
constexpr esp_err_t ESP_ERR_INVALID_ARG = 0x102;
constexpr esp_err_t ESP_ERR_INVALID_STATE = 0x103;
constexpr esp_err_t ESP_ERR_TIMEOUT = 0x107;
enum gpio_num_t { GPIO_NUM_1 = 1, GPIO_NUM_2 = 2 };
inline bool fail_reset;
inline esp_err_t gpio_reset_pin(gpio_num_t pin) {
    return pin == GPIO_NUM_2 && fail_reset ? -1 : ESP_OK;
}
