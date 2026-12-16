#pragma once

#include "data_plane.h"
#include "shot_sound_pcm.h"

namespace coffee_shot_sounds {

enum class Cue { None, Start, PreinfusionEnd, End, Wake, Standby,
                 SteamStart, SteamEnd };

constexpr uint8_t kVolume = COFFEE_SOUND_DEFAULT_VOLUME;
// Keep the 12 kHz source PCM in flash and render it at 24 kHz. Two DMA
// descriptors are the driver's supported minimum; 256-frame buffers preserve
// the existing mixer task stack size.
constexpr uint32_t kOutputSampleRate = 24000;
constexpr size_t kDmaBufferCount = 2;
constexpr size_t kDmaBufferLength = 256;

template <typename Speaker>
void play(Speaker &speaker, Cue cue) {
    // All samples remain in flash until the asynchronous mixer finishes.
    struct Sample {const int8_t *pcm; size_t length;};
    static constexpr Sample samples[] = {
        {kStartPcm, sizeof(kStartPcm)},
        {kPreinfusionEndPcm, sizeof(kPreinfusionEndPcm)},
        {kEndPcm, sizeof(kEndPcm)},
        {kWakePcm, sizeof(kWakePcm)},
        {kStandbyPcm, sizeof(kStandbyPcm)},
        {kSteamStartPcm, sizeof(kSteamStartPcm)},
        {kSteamEndPcm, sizeof(kSteamEndPcm)},
    };
    const unsigned index = static_cast<unsigned>(cue) - 1U;
    if (index >= sizeof(samples) / sizeof(*samples)) return;
    const auto &s = samples[index];
    speaker.playRaw(s.pcm, s.length, kSampleRate, false, 1, 7, true);
}

}  // namespace coffee_shot_sounds
