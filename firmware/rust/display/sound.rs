//! The display owner observes machine modes even when the panel sleeps.
//! Consume events while muted so unmuting never replays old audio.
use super::model::{LAST_SHOT_TIMER, SHOT_TIMER};

#[derive(Clone, Copy, Default, PartialEq, Debug)]
#[repr(u8)]
enum Cue {
    #[default]
    None,
    Start,
    PreinfusionEnd,
    End,
    Wake,
    Standby,
    SteamStart,
    SteamEnd,
}

#[derive(Default)]
#[repr(C)]
pub(super) struct Audio {
    now: u64,
    received: u64,
    admission: u64,
    extraction: u64,
    epoch: u32,
    timer: u8,
    source: u8,
    volume: u8,
    applied: u8,
    known: bool,
    steam_known: bool,
    steam: bool,
    muted: bool,
    ready: bool,
    active: bool,
    playing: bool,
    adjust: bool,
    start: bool,
    stop: bool,
    cue: Cue,
}

const _: () = assert!(size_of::<Audio>() == 56 && core::mem::offset_of!(Audio, cue) == 50);

#[derive(Default)]
pub(super) struct Speaker {
    last_admission: u64,
    idle_since: u64,
    epoch: u32,
    power: Option<bool>,
    steam: Option<bool>,
    started: bool,
    running: bool,
    extracted: bool,
}

impl Speaker {
    fn mode(&mut self, audio: &Audio, fresh: bool) -> Cue {
        let on = fresh && audio.timer != 0;
        let steam = (on && audio.steam_known && audio.source != 0).then_some(audio.steam);
        let before = core::mem::replace(&mut self.steam, steam);
        if self.power.replace(on).is_some_and(|was| was != on) {
            return if on { Cue::Wake } else { Cue::Standby };
        }
        // Only a Gicar toggle or an LCC pump exit is an audible event.
        // An assumed brew baseline after a transport gap stays silent.
        match (before, steam, audio.source) {
            (Some(false), Some(true), 2 | 3) => Cue::SteamStart,
            (Some(true), Some(false), 2 | 3) => Cue::SteamEnd,
            _ => Cue::None,
        }
    }

    fn reset(&mut self) {
        self.started = false;
        self.running = false;
        self.extracted = false;
    }

    fn shot(&mut self, audio: &Audio, fresh: bool) -> Cue {
        if !fresh || self.epoch != audio.epoch {
            self.epoch = audio.epoch;
            self.reset();
        }
        if !fresh {
            return Cue::None;
        }
        if audio.admission != 0 && self.last_admission != audio.admission {
            self.last_admission = audio.admission;
            self.started = true;
            self.running = audio.timer == SHOT_TIMER;
            self.extracted = false;
            return Cue::Start;
        }
        if audio.timer == SHOT_TIMER {
            if self.started {
                self.running = true;
                if !self.extracted && audio.extraction != 0 {
                    self.extracted = true;
                    return Cue::PreinfusionEnd;
                }
            }
            return Cue::None;
        }
        // Preheat can begin while the previous shot time is still visible.
        if audio.admission != 0 && !self.running {
            return Cue::None;
        }
        let end = self.running && self.started && audio.timer == LAST_SHOT_TIMER;
        self.reset();
        if end { Cue::End } else { Cue::None }
    }

    pub(super) fn plan(&mut self, audio: &mut Audio) -> bool {
        if !audio.ready {
            return false;
        }
        let fresh = audio.received != 0
            && audio.received <= audio.now
            && audio.now - audio.received <= 5_000_000;
        let mode = self.mode(audio, fresh);
        let shot = self.shot(audio, fresh && audio.known);
        audio.adjust = audio.volume != audio.applied;
        audio.applied = audio.volume;
        audio.cue = if audio.muted || audio.volume == 0 {
            Cue::None
        } else if mode != Cue::None {
            mode
        } else {
            shot
        };
        audio.start = !audio.active && audio.cue != Cue::None;
        audio.stop = audio.active && (audio.muted || audio.volume == 0);

        // PCM reaching DMA precedes audible completion. A sequence of
        // overdue display turns cannot shorten the drain interval.
        if !audio.active || audio.stop || audio.cue != Cue::None || audio.playing {
            self.idle_since = 0;
        } else if self.idle_since == 0 || self.idle_since > audio.now {
            self.idle_since = audio.now;
        } else if audio.now - self.idle_since >= 200_000 {
            self.idle_since = 0;
            audio.stop = true;
        }
        audio.adjust || audio.stop || audio.cue != Cue::None
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[repr(C)]
struct Host {
    initialized: u64,
    speaker: core::mem::MaybeUninit<Speaker>,
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_test_audio(state: &mut Host, audio: &mut Audio) -> bool {
    const _: () = assert!(size_of::<Host>() <= 40 && align_of::<Host>() <= 8);
    if state.initialized == 0 {
        state.speaker.write(Speaker::default());
        state.initialized = 1;
    }
    // SAFETY: the harness supplies an exclusively borrowed zeroed slot
    // and retains its initialized contents between observations.
    unsafe { state.speaker.assume_init_mut().plan(audio) }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn preheat_cancellation_and_epoch_changes_do_not_replay_admission() {
        let mut speaker = Speaker::default();
        for (fresh, timer, admission, extraction, epoch, expected) in [
            (true, SHOT_TIMER, 0, 0, 1, Cue::None),
            (true, 2, 0, 0, 1, Cue::None),
            (true, LAST_SHOT_TIMER, 10, 0, 1, Cue::Start),
            (true, LAST_SHOT_TIMER, 10, 0, 1, Cue::None),
            (true, SHOT_TIMER, 10, 0, 1, Cue::None),
            (true, SHOT_TIMER, 10, 20, 1, Cue::PreinfusionEnd),
            (true, SHOT_TIMER, 10, 20, 1, Cue::None),
            (true, LAST_SHOT_TIMER, 0, 20, 1, Cue::End),
            (true, LAST_SHOT_TIMER, 0, 20, 1, Cue::None),
            (true, LAST_SHOT_TIMER, 30, 0, 1, Cue::Start),
            (true, LAST_SHOT_TIMER, 0, 0, 1, Cue::None),
            (true, 2, 0, 0, 1, Cue::None),
            (true, 2, 40, 0, 1, Cue::Start),
            (false, SHOT_TIMER, 40, 0, 1, Cue::None),
            (true, SHOT_TIMER, 40, 0, 1, Cue::None),
            (true, LAST_SHOT_TIMER, 0, 0, 1, Cue::None),
            (true, 2, 50, 0, 1, Cue::Start),
            (true, SHOT_TIMER, 50, 0, 2, Cue::None),
            (true, LAST_SHOT_TIMER, 0, 0, 2, Cue::None),
            (false, 2, 60, 0, 2, Cue::None),
        ] {
            let input = Audio {
                timer,
                admission,
                extraction,
                epoch,
                ..Audio::default()
            };
            assert_eq!(speaker.shot(&input, fresh), expected);
        }
    }
}
