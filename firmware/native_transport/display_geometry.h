#ifndef COFFEE_DISPLAY_GEOMETRY_H
#define COFFEE_DISPLAY_GEOMETRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_DISPLAY_ROTATION_COUNT 4U
#define COFFEE_DISPLAY_DEFAULT_ROTATION 1U
#define COFFEE_DISPLAY_ROTATION_ERROR_NONE 0U
#define COFFEE_DISPLAY_ROTATION_ERROR_CANVAS 1U
#define COFFEE_DISPLAY_PORTRAIT_WIDTH 240U
#define COFFEE_DISPLAY_PORTRAIT_HEIGHT 320U
#define COFFEE_DISPLAY_LANDSCAPE_WIDTH 320U
#define COFFEE_DISPLAY_LANDSCAPE_HEIGHT 240U
#define COFFEE_DISPLAY_MAX_WIDTH 320U
#define COFFEE_DISPLAY_MAX_HEIGHT 320U
#define COFFEE_DISPLAY_MAX_PIXELS \
    (COFFEE_DISPLAY_PORTRAIT_WIDTH * COFFEE_DISPLAY_PORTRAIT_HEIGHT)
#define COFFEE_DISPLAY_MAX_CAPTURE_BYTES (COFFEE_DISPLAY_MAX_PIXELS * 3U)

typedef struct {
    uint8_t rotation;
    uint16_t width;
    uint16_t height;
    uint32_t generation;
} coffee_display_geometry_t;

static inline bool coffee_display_geometry_for_rotation(
    uint8_t rotation, coffee_display_geometry_t *geometry) {
    if (geometry == NULL || rotation >= COFFEE_DISPLAY_ROTATION_COUNT)
        return false;
    geometry->rotation = rotation;
    geometry->width = (rotation & 1U) != 0U ?
        COFFEE_DISPLAY_LANDSCAPE_WIDTH : COFFEE_DISPLAY_PORTRAIT_WIDTH;
    geometry->height = (rotation & 1U) != 0U ?
        COFFEE_DISPLAY_LANDSCAPE_HEIGHT : COFFEE_DISPLAY_PORTRAIT_HEIGHT;
    geometry->generation = 0;
    return true;
}

static inline bool coffee_display_geometry_valid(
    const coffee_display_geometry_t *geometry) {
    coffee_display_geometry_t expected;
    return geometry != NULL && coffee_display_geometry_for_rotation(
        geometry->rotation, &expected) &&
        geometry->width == expected.width && geometry->height == expected.height;
}

#endif
