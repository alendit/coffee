//! Synchronous borrows of disjoint fields in the telemetry worker. C++
//! decodes the queue union before lending its active payload.
use super::{CaptureTurn, Cycle, MachineSnapshot, MeterView, Record, Recorder, RxFrame, Signals};
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_stop(c: &Cycle, s: &Signals, start: u64) -> bool {
    c.machine_stop(s, start)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_sample(c: &mut Cycle, temp: f32, offset: f32) {
    c.sample(temp, offset);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_stale(c: &mut Cycle, s: &mut Signals) {
    c.stale(s);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_gicar(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    frame: &RxFrame,
    at: u64,
    m: &MeterView,
) {
    c.receive(s, rec, frame, at, m);
}

#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_timeout(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    at: u64,
) -> bool {
    c.stale_gap(s, rec, at)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_drop(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    count: u32,
    at: u64,
) -> bool {
    c.dropped(s, rec, count, at)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_loss(c: &mut Cycle, s: &mut Signals, rec: &mut Recorder, at: u64) {
    c.transport_loss(s, rec, at);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_boundary(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    at: u64,
    run: &super::StopRun,
) {
    c.new_run(s, rec, at, run);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_telemetry_publish(
    c: &Cycle,
    s: &mut Signals,
    m: &MeterView,
    out: &mut MachineSnapshot,
    at: u64,
) {
    out.publish(c, s, m, at);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_machine_refresh(out: &mut MachineSnapshot, at: u64) {
    out.refresh(at);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_temperature_profile(
    brew: f32,
    steam: f32,
    known: bool,
    mode: bool,
    target: &mut f32,
    offset: &mut f32,
) -> bool {
    let (t, d, active) = crate::temperature::profile(brew, steam, known, mode);
    *target = t;
    *offset = d;
    active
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
#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
use crate::{
    pump::state::Access,
    recorder::Recording,
    snapshots::{RecipeEvent, Start, TraceEntry},
};

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
unsafe extern "C" {
    fn coffee_record_identity(start: &mut Start);
    safe fn coffee_record_waiting() -> bool;
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
pub(super) fn identity(_guard: &Access, start: &mut Start) {
    // The guard covers the same identities as the selected recipe.
    unsafe { coffee_record_identity(start) }
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
pub(super) fn waiting() -> bool {
    coffee_record_waiting()
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_event(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recording,
    event: &RecipeEvent,
    trace: Option<&TraceEntry>,
    reason: Option<&[u8; 64]>,
) {
    c.event(s, rec, event, trace, reason)
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_drain(c: &mut Cycle, s: &mut Signals, rec: &mut Recording) -> bool {
    c.drain(s, &mut rec.recorder, &mut rec.pending)
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_recover(c: &mut Cycle, s: &mut Signals, rec: &mut Recording) {
    c.recover(s, rec)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_expire(c: &mut Cycle, now: u64, drained: bool) {
    c.cleaning.advance(now, drained);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cleaning_age(c: &mut Cycle, now: u64) {
    c.cleaning.age(now);
}
#[cfg(not(target_arch = "xtensa"))]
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

#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_thermal(
    c: &mut Cycle,
    s: &mut Signals,
    rec: &mut Recorder,
    brew: &super::Status,
    meter: &MeterView,
    inlet: &super::Inlet,
    input: &super::ThermalReading,
) {
    input.observe(c, s, rec, brew, meter, inlet);
}
