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
static const uint16_t kDisplayStage = 0x10e5;
static const uint16_t kDisplayStageAlternate = 0x1126;
static const uint16_t kDisplayStageSelected = 0x19ea;
static const uint16_t kDisplayPending = 0x5b2e;

#endif
