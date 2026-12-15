//! Synchronous telemetry boundary. The owner sees only the payload selected
//! by the command. Input views expire before the next queue receive.
use super::*;
use core::{ffi::c_void, mem::MaybeUninit};
include!(concat!(env!("OUT_DIR"), "/recorder_commands.rs"));

#[cfg(not(target_arch = "xtensa"))]
type Emit = unsafe extern "C" fn(*mut c_void, &mut ShotEvent, &mut u32) -> bool;
#[cfg(not(target_arch = "xtensa"))]
type Make = unsafe extern "C" fn(*mut c_void, u64, &mut Start) -> bool;

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn recorder_emit_event(
        context: *mut c_void,
        event: &mut ShotEvent,
        generation: &mut u32,
    ) -> bool;
    fn recorder_make_start(context: *mut c_void, at_us: u64, start: &mut Start) -> bool;
}

pub(super) struct Port {
    #[cfg(not(target_arch = "xtensa"))]
    emit: Option<Emit>,
    #[cfg(not(target_arch = "xtensa"))]
    make_start: Option<Make>,
    #[cfg(not(target_arch = "xtensa"))]
    emit_context: *mut c_void,
    #[cfg(not(target_arch = "xtensa"))]
    start_context: *mut c_void,
}

impl Port {
    pub(super) fn available(&self) -> bool {
        #[cfg(not(target_arch = "xtensa"))]
        {
            self.emit.is_some()
        }
        #[cfg(target_arch = "xtensa")]
        {
            true
        }
    }
    #[inline(never)]
    pub(super) fn emit(&self, event: &mut ShotEvent) -> bool {
        let mut generation = 0;
        // The queue copies one complete message. No pointer is retained.
        #[cfg(not(target_arch = "xtensa"))]
        {
            self.emit
                .is_some_and(|emit| unsafe { emit(self.emit_context, event, &mut generation) })
        }
        #[cfg(target_arch = "xtensa")]
        {
            unsafe { recorder_emit_event(core::ptr::null_mut(), event, &mut generation) }
        }
    }
    #[inline(never)]
    pub(super) fn start(&self, at_us: u64, start: &mut Start) -> bool {
        #[cfg(not(target_arch = "xtensa"))]
        {
            self.make_start
                .is_some_and(|make| unsafe { make(self.start_context, at_us, start) })
        }
        #[cfg(target_arch = "xtensa")]
        {
            unsafe { recorder_make_start(core::ptr::null_mut(), at_us, start) }
        }
    }
}

// Only simulations replace the platform. Production has two fixed imports.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_record_configure(
    owner: &mut Recorder,
    emit: Option<Emit>,
    emit_context: *mut c_void,
    make_start: Option<Make>,
    start_context: *mut c_void,
) {
    owner.writer.port = Port {
        emit,
        emit_context,
        make_start,
        start_context,
    };
}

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
    assert!(align_of::<Recorder>() <= 8);
    assert!(size_of::<Recorder>() <= STORAGE_BYTES);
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
                value.write(Backlog {
                    scale_depth: owner.pending_scale.count.into(),
                    scale_dropped: owner.pending_scale_dropped,
                    scale_high_water: owner.pending_scale_high_water,
                    pressure_depth: owner.pending_pressure.count.into(),
                    pressure_dropped: owner.pending_pressure_dropped,
                    pressure_high_water: owner.pending_pressure_high_water,
                });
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

#[unsafe(no_mangle)]
extern "C" fn coffee_shot_start_utc_for_capture(wall: i64, mono: u64, event: u64) -> i64 {
    if wall <= 0 || event > mono || event > i64::MAX as u64 {
        return 0;
    }
    (wall as u64).saturating_sub(mono - event) as i64
}
