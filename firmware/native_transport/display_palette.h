#ifndef COFFEE_DISPLAY_PALETTE_H
#define COFFEE_DISPLAY_PALETTE_H

#include <stdint.h>

/* CoreS3 RGB565. The retained layout in display_ui.py uses the same base
 * colors. Keep text backgrounds identical across native and retained draws. */
static const uint16_t kDisplayBackground = 0x10c4;
static const uint16_t kDisplayText = 0xffff;
static const uint16_t kDisplayMuted = 0xb63a;
static const uint16_t kDisplayLine = 0x63b1;
static const uint16_t kDisplayAccent = 0x9fdc;
static const uint16_t kDisplayAmber = 0xfdee;
static const uint16_t kDisplayError = 0xfbef;

static const uint16_t kDisplayBlue = 0x1dbf;
static const uint16_t kDisplayWeight = 0x57ba;
static const uint16_t kDisplayPump = 0xbcbf;
static const uint16_t kDisplayTarget = 0xd6fd;
static const uint16_t kDisplayGrid = 0x4b0e;
static const uint16_t kDisplayDayGrid = 0x29c9;
static const uint16_t kDisplayDayBar = 0x2497;
static const uint16_t kDisplayStageAlternate = 0x1126;
static const uint16_t kDisplayStageSelected = 0x19ea;

/* The same stage keeps its hue through live progress and review selection. */
typedef struct {
    uint16_t ink, band, selected, pending;
} coffee_stage_color_t;
static const coffee_stage_color_t kDisplayStages[] = {
    {0x467f, 0x1188, 0x124c, 0x22ad},
    {0xb4df, 0x2107, 0x398b, 0x520d},
    {0xfcad, 0x3104, 0x5185, 0x7206},
    {0x5716, 0x0985, 0x1248, 0x230a},
    {0xf478, 0x30e6, 0x5128, 0x69cb},
    {0xfe6c, 0x3143, 0x5204, 0x6ac5},
};
static const unsigned kDisplayStageColors = sizeof(kDisplayStages) / sizeof(kDisplayStages[0]);
static const unsigned kDisplayHeatLoading = kDisplayStageColors - 1;

#endif
