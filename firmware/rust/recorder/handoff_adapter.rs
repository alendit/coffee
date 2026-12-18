//! The queue adapter selects the initialized union member. Each observation
//! borrows it only for the duration of a call on the telemetry task.
use super::{
    Backlog, Cycle, DriveTelemetry, Live, PressureEvent, Recorder, Scale, ScaleEvent, StopSample,
    TraceEntry,
};
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_scale(c: &Cycle, rec: &mut Recorder, v: &ScaleEvent, loss: bool) {
    c.scale(rec, v, loss)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_pressure(c: &Cycle, rec: &mut Recorder, v: &PressureEvent, loss: bool) {
    c.pressure(rec, v, loss)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_readiness(rec: &mut Recorder, v: &Scale, at: u64) {
    rec.readiness(v, at)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_profile(rec: &mut Recorder, id: &[u8; 33], at: u64, point: &TraceEntry) {
    rec.profile_transition(id, at, point)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_live(
    c: &mut Cycle,
    rec: &Recorder,
    live: &mut Live,
    sample: &mut StopSample,
    backlog: &mut Backlog,
) {
    c.publish_live(rec, live, sample, backlog);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_progress(rec: &mut Recorder, drive: &DriveTelemetry, live: &mut Live) {
    rec.progress(drive, live)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_admit(rec: &mut Recorder, at: u64) {
    if at != 0 {
        rec.native_admission(at);
    }
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_steam(rec: &mut Recorder, at: u64) {
    rec.native_close_thermal_recovery(at, super::constants::THERMAL_CLOSE_STEAM);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_scale_drained(rec: &mut Recorder, at: u64) {
    rec.advance_scale_watermark(at);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_cycle_pressure_drained(rec: &mut Recorder, at: u64) {
    rec.flush_pending_pressure(at);
}
