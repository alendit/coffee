/* On the shared CoreS3 SPI bus, a high output latch alone does not prove
 * the LCD has released the bus. GPIO input readback must confirm it. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

enum {
    ESP_OK, GPIO_MODE_INPUT, GPIO_MODE_OUTPUT, GPIO_MODE_INPUT_OUTPUT,
    GPIO_PULLUP_ENABLE, GPIO_PULLDOWN_DISABLE, GPIO_INTR_DISABLE
};
enum { GPIO_NUM_3 = 3, GPIO_NUM_4 = 4 };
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
    assert(deassert_shared_lcd_cs());
    assert(output_enabled && latch);
    held_low = true;
    assert(!deassert_shared_lcd_cs());
}
