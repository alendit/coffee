//! Shared machine and display interpretation of steam mode and readiness.
#![forbid(unsafe_code)]

pub(crate) fn state(on: bool, temp: f32, target: f32) -> u8 {
    if !on || !temp.is_finite() || !target.is_finite() {
        0
    } else if temp < target - 2.0 {
        1
    } else if temp > target + 2.0 {
        6
    } else {
        2
    }
}

pub(crate) fn offset(known: bool, mode: bool) -> f32 {
    if known && mode { 0. } else { 10. }
}

pub(crate) fn profile(brew: f32, steam: f32, known: bool, mode: bool) -> (f32, f32, bool) {
    let active = known && mode;
    (
        if active { steam } else { brew },
        offset(known, mode),
        active,
    )
}
