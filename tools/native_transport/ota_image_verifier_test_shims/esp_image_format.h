#ifndef COFFEE_TEST_ESP_IMAGE_FORMAT_H
#define COFFEE_TEST_ESP_IMAGE_FORMAT_H

#include <stdint.h>

#define ESP_IMAGE_HEADER_MAGIC 0xE9
#define ESP_IMAGE_MAX_SEGMENTS 16

typedef struct __attribute__((packed)) {
    uint8_t magic;
    uint8_t segment_count;
    uint8_t spi_mode;
    uint8_t spi_speed : 4;
    uint8_t spi_size : 4;
    uint32_t entry_addr;
    uint8_t wp_pin;
    uint8_t spi_pin_drv[3];
    uint16_t chip_id;
    uint8_t min_chip_rev;
    uint16_t min_chip_rev_full;
    uint16_t max_chip_rev_full;
    uint8_t reserved[4];
    uint8_t hash_appended;
} esp_image_header_t;

typedef struct {
    uint32_t load_addr;
    uint32_t data_len;
} esp_image_segment_header_t;

_Static_assert(sizeof(esp_image_header_t) == 24,
               "test ESP image header must match the IDF wire size");
_Static_assert(sizeof(esp_image_segment_header_t) == 8,
               "test ESP segment header must match the IDF wire size");

#endif
