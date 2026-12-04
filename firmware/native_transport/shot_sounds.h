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
constexpr uint64_t kIdleReleaseGraceUs = 200000;

// Follow published machine modes independently of panel sleep and shot
// admission. Pack the mode history into one byte on the existing display stack.
class ModeObserver {
public:
    Cue update(bool machine_on, bool steam_known, bool steam_on,
               uint8_t steam_source) {
        const bool machine_changed = (state_ & kMachineKnown) &&
            machine_on != bool(state_ & kMachineOn);
        steam_known = machine_on && steam_known &&
            steam_source != COFFEE_STEAM_MODE_SOURCE_UNKNOWN;
        const bool steam_changed = steam_known && (state_ & kSteamKnown) &&
            steam_on != bool(state_ & kSteamOn);
        state_ = kMachineKnown | (machine_on ? kMachineOn : 0) |
            (steam_known ? kSteamKnown : 0) |
            (steam_known && steam_on ? kSteamOn : 0);
        if (machine_changed) return machine_on ? Cue::Wake : Cue::Standby;
        // Assumed brew is a reset baseline after startup/gaps, not a steam exit.
        if (!steam_changed ||
            (steam_source != COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE &&
             steam_source != COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT)) {
            return Cue::None;
        }
        return steam_on ? Cue::SteamStart : Cue::SteamEnd;
    }

private:
    enum : uint8_t { kMachineKnown = 1, kMachineOn = 2,
                     kSteamKnown = 4, kSteamOn = 8 };
    uint8_t state_ = 0;
};

// Used only by the display owner, before its asleep/unchanged-frame skips.
// Start follows the admission that begins shot preheat.
// No audio work is added to control or forwarding.
class Observer {
public:
    Cue update(bool fresh, uint8_t timer, uint64_t admission_us,
               uint64_t normal_brew_start_us, uint32_t lifecycle_epoch) {
        if (!fresh || epoch_ != lifecycle_epoch) {
            running_ = started_ = extraction_ = false;
            epoch_ = lifecycle_epoch;
        }
        if (!fresh) return Cue::None;
        if (admission_us != 0 && admission_us != admission_us_) {
            admission_us_ = admission_us;
            started_ = true;
            running_ = timer == COFFEE_MACHINE_TIMER_SHOT;
            extraction_ = false;
            return Cue::Start;
        }
        if (timer == COFFEE_MACHINE_TIMER_SHOT) {
            if (!started_) return Cue::None;
            running_ = true;
            if (!extraction_ && normal_brew_start_us != 0) {
                extraction_ = true;
                return Cue::PreinfusionEnd;
            }
            return Cue::None;
        }
        const bool ended = running_ && started_ &&
            timer == COFFEE_MACHINE_TIMER_LAST_SHOT;
        // Preheat can begin from READY or LAST_SHOT.
        if (admission_us != 0 && !running_) return Cue::None;
        running_ = started_ = extraction_ = false;
        return ended ? Cue::End : Cue::None;
    }

private:
    uint32_t epoch_ = 0;
    uint64_t admission_us_ = 0;
    bool running_ = false;
    bool started_ = false;
    bool extraction_ = false;
};

template <typename Speaker>
void play(Speaker &speaker, Cue cue) {
    // Static flash samples stay valid until the asynchronous mixer finishes.
    // A new event replaces the previous cue rather than building a backlog.
    switch (cue) {
        case Cue::Start:
            speaker.playRaw(kStartPcm, sizeof(kStartPcm), kSampleRate,
                            false, 1, 7, true);
            break;
        case Cue::PreinfusionEnd:
            speaker.playRaw(kPreinfusionEndPcm, sizeof(kPreinfusionEndPcm),
                            kSampleRate, false, 1, 7, true);
            break;
        case Cue::End:
            speaker.playRaw(kEndPcm, sizeof(kEndPcm), kSampleRate,
                            false, 1, 7, true);
            break;
        case Cue::Wake:
            speaker.playRaw(kWakePcm, sizeof(kWakePcm), kSampleRate,
                            false, 1, 7, true);
            break;
        case Cue::Standby:
            speaker.playRaw(kStandbyPcm, sizeof(kStandbyPcm), kSampleRate,
                            false, 1, 7, true);
            break;
        case Cue::SteamStart:
            speaker.playRaw(kSteamStartPcm, sizeof(kSteamStartPcm), kSampleRate,
                            false, 1, 7, true);
            break;
        case Cue::SteamEnd:
            speaker.playRaw(kSteamEndPcm, sizeof(kSteamEndPcm), kSampleRate,
                            false, 1, 7, true);
            break;
        case Cue::None: break;
    }
}

}  // namespace coffee_shot_sounds
