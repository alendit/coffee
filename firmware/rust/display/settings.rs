//! A workspace replaces either preference in one write. Each read is
//! self-contained and publishes no pointers or other shared state.
#![forbid(unsafe_code)]
use super::SleepSettings;
use core::sync::atomic::{AtomicU32, Ordering::Relaxed};

static SOUND: AtomicU32 = AtomicU32::new(80);

pub(super) fn set_sound(volume: i32, muted: bool) -> bool {
    let Ok(volume) = u8::try_from(volume) else {
        return false;
    };
    SOUND.store(u32::from(volume) | (u32::from(muted) << 8), Relaxed);
    true
}

#[cfg(any(test, target_arch = "xtensa", feature = "screen-host"))]
pub(super) fn sound() -> (u8, bool) {
    let value = SOUND.load(Relaxed);
    (value as u8, value & 256 != 0)
}

// Each half contains a minute of day and one flag. The two endpoints
// must belong to the same schedule, even during a workspace update.
const FLAG: u16 = 1 << 15;
const fn word(enabled: bool, scheduled: bool, start: u16, end: u16) -> u32 {
    let low = if enabled { start | FLAG } else { start };
    let high = if scheduled { end | FLAG } else { end };
    low as u32 | ((high as u32) << 16)
}
static SLEEP: AtomicU32 = AtomicU32::new(word(true, true, 22 * 60, 7 * 60));

pub(super) fn set_sleep(enabled: i32, scheduled: i32, start: i32, end: i32) -> bool {
    if !matches!(enabled, 0 | 1)
        || !matches!(scheduled, 0 | 1)
        || !(0..1440).contains(&start)
        || !(0..1440).contains(&end)
        || (enabled == 1 && scheduled == 1 && start == end)
    {
        return false;
    }
    SLEEP.store(
        word(enabled == 1, scheduled == 1, start as u16, end as u16),
        Relaxed,
    );
    true
}

pub(super) fn sleep() -> SleepSettings {
    let value = SLEEP.load(Relaxed);
    let low = value as u16;
    let high = (value >> 16) as u16;
    SleepSettings {
        enabled: low & FLAG != 0,
        scheduled: high & FLAG != 0,
        start: low & !FLAG,
        end: high & !FLAG,
    }
}
