//! All loans refer to separate fields of the telemetry worker or the
//! immutable queue item. They expire before either frame parser can run.
use super::{CaptureTurn, Cleaning, Record, Recorder, Signals};

#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_reset(c: &mut Cleaning, s: &mut Signals, level: &mut i32) {
    c.reset(s, level);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_expire(c: &mut Cleaning, now: u64, drained: bool) {
    c.advance(now, drained);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_age(c: &mut Cleaning, now: u64) {
    c.age(now);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_live(c: &mut Cleaning, phase: u8) {
    c.live(phase);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_buttons(
    c: &mut Cleaning,
    s: &mut Signals,
    level: &mut i32,
    rec: &mut Recorder,
    start: u64,
    pressed: bool,
    steam: bool,
) -> u8 {
    c.buttons(s, level, rec, start, pressed, steam) as u8
}
#[unsafe(no_mangle)]
extern "C" fn coffee_telemetry_route(
    c: &mut Cleaning,
    s: &mut Signals,
    level: &mut i32,
    rec: &mut Recorder,
    r: &Record,
    turn: &mut CaptureTurn,
) {
    turn.route(c, s, level, rec, r);
}
