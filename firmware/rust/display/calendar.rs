//! Fixed-width UTC on the panel, and the local minute for sleep schedules.
//! No locale data, heap, timezone lock or printf machinery on a frame.
use super::SleepSettings;

struct Utc {
    year: u32,
    month: u32,
    day: u32,
    sunday_based: u32,
    hour: u32,
    minute: u32,
}

impl Utc {
    fn at(seconds: i64) -> Option<Self> {
        // Bound both the four-digit label and the day arithmetic. The
        // unsynchronized board clock begins at the Unix epoch.
        if !(-62_135_596_800..253_402_300_800).contains(&seconds) {
            return None;
        }
        let days = seconds.div_euclid(86_400) as i32;
        let time = (seconds - i64::from(days) * 86_400) as u32;
        // Count Gregorian cycles from March 1 so the leap day ends a year.
        let civil = (days + 719_468) as u32;
        let era = civil / 146_097;
        let d = civil % 146_097;
        let y = (d - d / 1460 + d / 36524 - d / 146096) / 365;
        let day_in_year = d - (365 * y + y / 4 - y / 100);
        let m = (5 * day_in_year + 2) / 153;
        let month = if m < 10 { m + 3 } else { m - 9 };
        Some(Self {
            year: era * 400 + y + u32::from(month < 3),
            month,
            day: day_in_year - (153 * m + 2) / 5 + 1,
            sunday_based: (days + 4).rem_euclid(7) as u32,
            hour: time / 3600,
            minute: time / 60 % 60,
        })
    }

    fn local_minute(&self) -> i32 {
        // The last Sunday of March and October changes offset at 01:00 UTC.
        let after =
            self.day >= 25 + self.sunday_based && (self.sunday_based != 0 || self.hour >= 1);
        let summer =
            (4..10).contains(&self.month) || self.month == 3 && after || self.month == 10 && !after;
        (((self.hour + 1 + u32::from(summer)) * 60 + self.minute) % 1440) as i32
    }
}

#[cfg(any(feature = "logs-host", target_arch = "xtensa", test))]
pub(crate) fn capture_stamp(seconds: i64) -> Option<[u8; 16]> {
    let t = Utc::at(seconds)?;
    if t.year < 2024 {
        return None;
    }
    let [a, b] = digits(t.year / 100);
    let [c, d] = digits(t.year % 100);
    let [e, f] = digits(t.month);
    let [g, h] = digits(t.day);
    let [i, j] = digits(t.hour);
    let [k, l] = digits(t.minute);
    let [m, n] = digits(seconds.rem_euclid(60) as u32);
    Some([a, b, c, d, e, f, g, h, b'T', i, j, k, l, m, n, b'Z'])
}

#[test]
fn utc_capture_filename() {
    assert_eq!(capture_stamp(1_704_067_199), None);
    assert_eq!(capture_stamp(1_709_183_043), Some(*b"20240229T050403Z"));
}
fn digits(value: u32) -> [u8; 2] {
    [b'0' + (value / 10) as u8, b'0' + (value % 10) as u8]
}

#[unsafe(no_mangle)]
#[inline(never)]
pub extern "C" fn coffee_display_utc(seconds: i64, text: &mut [u8; 24]) {
    let Some(t) = Utc::at(seconds) else {
        text[0] = 0;
        return;
    };
    let [a, b] = digits(t.day);
    let [c, d] = digits(t.month);
    let [e, f] = digits(t.year / 100);
    let [g, h] = digits(t.year % 100);
    let [i, j] = digits(t.hour);
    let [k, l] = digits(t.minute);
    *text = [
        a, b, b'.', c, d, b'.', e, f, g, h, b' ', i, j, b':', k, l, b' ', b'U', b'T', b'C', 0, 0,
        0, 0,
    ];
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_berlin_minute(now: i64) -> i32 {
    if now < 1_577_836_800 {
        return -1;
    }
    Utc::at(now).map_or(-1, |t| t.local_minute())
}

#[repr(C)]
pub struct Schedule {
    minute: i64,
    local: i32,
}

impl Default for Schedule {
    fn default() -> Self {
        Self {
            minute: -1,
            local: -1,
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_test_allows_sleep(clock: &mut Schedule, now: i64) -> bool {
    allows_sleep(clock, &super::settings::sleep(), now)
}

pub(super) fn allows_sleep(clock: &mut Schedule, settings: &SleepSettings, now: i64) -> bool {
    if !settings.enabled || !settings.scheduled {
        return settings.enabled;
    }
    if now / 60 != clock.minute {
        clock.minute = now / 60;
        clock.local = coffee_berlin_minute(now);
    }
    if clock.local < 0 {
        return false;
    }
    let after_start = clock.local >= i32::from(settings.start);
    let before_end = clock.local < i32::from(settings.end);
    if settings.start > settings.end {
        after_start || before_end
    } else {
        after_start && before_end
    }
}
