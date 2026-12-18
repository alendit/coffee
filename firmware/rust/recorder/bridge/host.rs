use super::*;
use core::mem::MaybeUninit;
#[repr(C)]
struct Message<'a> {
    at: u64,
    expected: u64,
    temperature: f32,
    offset: f32,
    flags: u32,
    action: u8,
    status: u8,
    reason: u8,
    reserved: u8,
    text: *const u8,
    start: Option<&'a Start>,
    thermal: Option<&'a ThermalObservation>,
    scale: Option<&'a ScaleEvent>,
    pressure: Option<&'a PressureEvent>,
    preinfusion: Option<&'a Preinfusion>,
    trace: Option<&'a TraceEntry>,
    capture: Option<&'a Record>,
    live: Option<&'a mut MaybeUninit<Live>>,
    stop: Option<&'a mut MaybeUninit<StopSample>>,
    discarded: Option<&'a mut MaybeUninit<[u8; 33]>>,
    backlog: Option<&'a mut MaybeUninit<Backlog>>,
}

impl Message<'_> {
    fn text(&self) -> Option<&[u8]> {
        if self.text.is_null() {
            return None;
        }
        let mut n = 0;
        // Only read to the first zero or the wire limit. Short C strings
        // need not reserve storage for the full constant-sized field.
        let limit = if self.action == STOP { 63 } else { 33 };
        unsafe {
            while n < limit && *self.text.add(n) != 0 {
                n += 1;
            }
            Some(core::slice::from_raw_parts(self.text, n))
        }
    }
}

const _: () = {
    assert!(size_of::<Message>() == 32 + 12 * size_of::<usize>());
};

// Keep the detached samples in their respective handlers. Inlining their
// scratch here also charges it on the nested gap and terminal paths.
#[unsafe(no_mangle)]
extern "C" fn coffee_recorder_step(owner: &mut Recorder, m: &mut Message) -> u64 {
    let at = m.at;
    match m.action {
        REQUEST => owner.native_request(at, m.text(), m.start),
        ADMIT => owner.native_admission(at),
        START => owner.native_start(at),
        NORMAL => owner.native_normal_brew_start(at),
        STOP => owner.native_stop(at, m.status, m.reason, m.text().unwrap_or_default()),
        CANCEL => owner.native_cancel(at),
        CLOSE => owner.native_close_thermal_recovery(at, m.reason),
        CYCLE => owner.qualified_cycle(at, m.temperature, m.offset, m.status != 0),
        GAP => owner.transport_gap(at, m.flags),
        STALE => owner.stale_machine(at),
        BOUNDARY => owner.uart_run_boundary(at),
        SCALE_WATERMARK => owner.advance_scale_watermark(at),
        PRESSURE_WATERMARK => owner.flush_pending_pressure(at),
        PROFILE => {
            if let (Some(id), Some(entry)) = (m.text(), m.trace) {
                owner.profile_transition(id, at, entry);
            }
        }
        THERMAL => {
            if let Some(value) = m.thermal {
                owner.thermal_observation(value);
            }
        }
        SCALE => {
            if let Some(value) = m.scale {
                owner.scale_event(value);
            }
        }
        PRESSURE => {
            if let Some(value) = m.pressure {
                owner.pressure_event(value);
            }
        }
        PREINFUSION => {
            if let Some(value) = m.preinfusion {
                owner.cup.preinfusion_update(value);
            }
        }
        CAPTURE => {
            if let Some(value) = m.capture {
                owner.capture_output(value);
            }
        }
        LIVE => {
            if let Some(value) = &mut m.live {
                owner.live_summary(value.write(Live::EMPTY));
            }
            if let Some(value) = &mut m.backlog {
                value.write(owner.depths());
            }
            if let Some(value) = &mut m.stop {
                owner
                    .cup
                    .stop_input_scale_sample(value.write(StopSample::EMPTY));
            }
        }
        DISCARD => {
            if let Some(value) = &mut m.discarded {
                return owner
                    .discard_current(at, m.expected, value.write([0; 33]))
                    .into();
            }
        }
        OWNS => {
            return m
                .text()
                .is_some_and(|id| owner.owns_native_lifecycle(id))
                .into();
        }
        ACTIVE_NOW => return owner.cup.active.into(),
        TAIL => return owner.cup.tail_active.into(),
        TRACING => return owner.thermal_trace_active.into(),
        RECOVERING => return owner.thermal_recovery_active.into(),
        ONSET => return owner.thermal_cup_onset(),
        PARTIAL => return owner.cycle_count.into(),
        LAST => return owner.last_closed_end_us,
        _ => {}
    }
    0
}
