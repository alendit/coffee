#ifndef COFFEE_SHOT_JSON_H
#define COFFEE_SHOT_JSON_H

#include <stddef.h>
#include <stdint.h>

#include "shot_store.h"

#ifdef __cplusplus
extern "C" {
#endif

size_t coffee_shot_json_recipe(const coffee_shot_recipe_t *recipe,
                               char *output, size_t capacity);
size_t coffee_shot_json_recipe_page(const coffee_shot_recipe_page_t *page,
                                    uint32_t offset, char *output,
                                    size_t capacity);
size_t coffee_shot_json_recipe_page_bounded(
    const coffee_shot_recipe_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);
size_t coffee_shot_json_shot_page(const coffee_shot_page_t *page,
                                  uint32_t offset, char *output,
                                  size_t capacity);
size_t coffee_shot_json_shot_statistics_page(
    const coffee_shot_statistics_page_t *page, char *output, size_t capacity);
size_t coffee_shot_json_review(const coffee_shot_review_t *review,
                               char *output, size_t capacity);
size_t coffee_shot_json_shot_detail(const coffee_shot_record_t *record,
                                    char *output, size_t capacity);
size_t coffee_shot_json_sample_page(const coffee_shot_sample_page_t *page,
                                    uint32_t offset, char *output,
                                    size_t capacity);
size_t coffee_shot_json_sample_page_bounded(
    const coffee_shot_sample_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);
size_t coffee_shot_json_sample_page_columns_bounded(
    const coffee_shot_sample_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);
size_t coffee_shot_json_thermal_page_columns_bounded(
    const coffee_shot_sample_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);
size_t coffee_shot_json_scale_event_page_bounded(
    const coffee_shot_scale_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);
size_t coffee_shot_json_scale_event_page_columns_bounded(
    const coffee_shot_scale_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);
size_t coffee_shot_json_pressure_event_page_bounded(
    const coffee_shot_pressure_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);
size_t coffee_shot_json_pressure_event_page_columns_bounded(
    const coffee_shot_pressure_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof);

#ifdef __cplusplus
}
#endif

#endif
