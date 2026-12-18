//! Synchronous borrows of disjoint fields in the telemetry worker. C++
//! decodes the queue union before lending its active payload.
use super::{
    CaptureTurn, Cycle, RecipeEvent, Record, Recorder, RxFrame, Signals, Start, TraceEntry,
    cycle::Payload,
};
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_stop(c: &Cycle, s: &Signals, start: u64) -> bool {
    c.machine_stop(s, start)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_timer(
    c: &Cycle,
    now: u64,
    available: bool,
    temp: f32,
    target: f32,
    seconds: &mut u32,
) -> u8 {
    c.timer(now, available, temp, target, seconds)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_sample(c: &mut Cycle, temp: f32, offset: f32) {
    c.sample(temp, offset);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_stale(c: &mut Cycle, s: &mut Signals) {
    c.stale(s);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_drop(c: &mut Cycle, s: &mut Signals, now: u64) {
    c.drop_count(s, now);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_boundary(c: &mut Cycle, rec: &mut Recorder, at: u64) {
    c.boundary(rec, at);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_gap(c: &mut Cycle, s: &mut Signals, rec: &mut Recorder, at: u64) {
    c.gap(s, rec, at);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_egress(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    r: &Record,
    at: u64,
) {
    c.egress(s, rec, r, at);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_lcc(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &Recorder,
    r: Option<&Record>,
    frame: &RxFrame,
    at: u64,
    now: u64,
    steam: bool,
) {
    c.lcc(s, rec, r, frame, at, now, steam);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_event(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    e: &RecipeEvent,
    start: Option<&Start>,
    current: bool,
    trace: Option<&TraceEntry>,
    pump_id: Option<&[u8; 33]>,
    reason: Option<&[u8; 64]>,
) -> bool {
    c.event(
        s,
        rec,
        e,
        Payload {
            start,
            current,
            trace,
            pump_id,
            reason,
        },
    )
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_reset(c: &mut Cycle, s: &mut Signals) {
    c.reset_edges(s);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_expire(c: &mut Cycle, now: u64, drained: bool) {
    c.cleaning.advance(now, drained);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_age(c: &mut Cycle, now: u64) {
    c.cleaning.age(now);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_live(c: &mut Cycle, phase: u8) {
    c.cleaning.live(phase);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_buttons(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    pressed: bool,
    steam: bool,
    power_on: bool,
) -> bool {
    c.buttons(s, rec, pressed, steam, power_on)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_telemetry_route(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    r: &Record,
    turn: &mut CaptureTurn,
) {
    c.route(s, rec, r, turn);
}
