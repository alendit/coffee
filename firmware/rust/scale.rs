//! Bookoo BLE advertisements, notification handoff, filtering and live state.
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;

mod diagnostics;
mod diagnostics_adapter;
mod gatt;
mod handoff;
mod handoff_adapter;
mod lifecycle;
mod lifecycle_adapter;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
mod manager;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
mod manager_adapter;
mod probe;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
mod publication;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
mod publication_adapter;
pub(crate) mod quality;
mod tare;
mod timer;
mod trace;
mod trace_adapter;

const FRAME_BYTES: usize = 20;
const CAPACITY: usize = 8;
const VALID: i32 = 0;
const INVALID: i32 = 1;
const STALE: i32 = 2;

#[derive(Default, Clone, Copy, PartialEq)]
#[repr(C)]
pub struct Decoded {
    weight_cg: i32,
    flow_cg_s: i32,
    scale_timer_ms: u32,
    display_unit_code: u8,
    battery_percent: u8,
    smoothing: u8,
    raw_byte_18: u8,
}

use crate::recorder::constants::{
    SCALE_QUALITY, SCALE_REASON_MALFORMED, SCALE_REASON_STALE_GENERATION, SCALE_SAMPLE,
};
pub use crate::snapshots::RawFrame;

impl Default for RawFrame {
    fn default() -> Self {
        Self::EMPTY
    }
}

#[derive(Default, Clone, Copy, PartialEq)]
#[repr(C)]
pub struct Snapshot {
    valid: bool,
    decoded: Decoded,
    filtered_weight_cg: i32,
    received_us: u64,
    generation: u32,
    sequence: u32,
    invalid_frames: u32,
    stale_generation_frames: u32,
    lost_frames: u32,
}

pub use crate::snapshots::ScaleEvent as Event;

impl Default for Event {
    fn default() -> Self {
        Self::EMPTY
    }
}

#[derive(Default, Clone, Copy)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Live {
    connected: bool,
    generation: u32,
    sample: Snapshot,
}

#[derive(Default)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Processor {
    generation: u32,
    invalid_frames: u32,
    stale_generation_frames: u32,
    latest: Snapshot,
    weight_history: [i32; 3],
    weight_history_count: u8,
    weight_history_next: u8,
}

fn decode(b: &[u8; FRAME_BYTES]) -> Option<Decoded> {
    if b[0] != 3
        || b[1] != 0x0b
        || !matches!(b[5], 1 | 2)
        || b[13] > 100
        || b.iter().fold(0, |sum, x| sum ^ x) != 0
    {
        return None;
    }
    fn signed(sign: u8, magnitude: i32) -> Option<i32> {
        match sign {
            b'-' => Some(-magnitude),
            b'+' => Some(magnitude),
            _ => None,
        }
    }
    Some(Decoded {
        weight_cg: signed(b[6], i32::from_be_bytes([0, b[7], b[8], b[9]]))?,
        flow_cg_s: signed(b[10], i32::from_be_bytes([0, 0, b[11], b[12]]))?,
        scale_timer_ms: u32::from_be_bytes([0, b[2], b[3], b[4]]),
        display_unit_code: b[5],
        battery_percent: b[13],
        smoothing: b[17],
        raw_byte_18: b[18],
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_scale_decode_frame(
    bytes: *const u8,
    len: usize,
    out: Option<&mut MaybeUninit<Decoded>>,
) -> bool {
    let Some(out) = out else {
        return false;
    };
    // Only form an array reference after the foreign caller reports a full frame.
    let sample = if len == FRAME_BYTES {
        unsafe { bytes.cast::<[u8; FRAME_BYTES]>().as_ref() }.and_then(decode)
    } else {
        None
    };
    out.write(sample.unwrap_or_default());
    sample.is_some()
}

impl Processor {
    fn filter(&mut self, weight: i32) -> i32 {
        if self.weight_history_count == 0 {
            self.weight_history = [weight; 3];
            self.weight_history_count = 1;
            self.weight_history_next = 1;
        } else {
            let slot = self.weight_history_next % 3;
            self.weight_history[slot as usize] = weight;
            self.weight_history_next = (slot + 1) % 3;
            self.weight_history_count = self.weight_history_count.saturating_add(1).min(3);
        }
        let [a, b, c] = self.weight_history;
        crate::median3(a, b, c)
    }

    fn process(&mut self, frame: &RawFrame, lost: u32) -> i32 {
        let result = if frame.generation != self.generation {
            self.stale_generation_frames = self.stale_generation_frames.wrapping_add(1);
            STALE
        } else if let Some(sample) =
            decode(&frame.bytes).filter(|_| frame.length as usize == FRAME_BYTES)
        {
            self.latest.valid = true;
            self.latest.decoded = sample;
            self.latest.filtered_weight_cg = self.filter(sample.weight_cg);
            self.latest.received_us = frame.received_us;
            self.latest.generation = frame.generation;
            self.latest.sequence = self.latest.sequence.wrapping_add(1);
            VALID
        } else {
            self.invalid_frames = self.invalid_frames.wrapping_add(1);
            INVALID
        };
        self.latest.invalid_frames = self.invalid_frames;
        self.latest.stale_generation_frames = self.stale_generation_frames;
        self.latest.lost_frames = lost;
        result
    }

    fn new_generation(&mut self) -> u32 {
        self.generation = self.generation.wrapping_add(1).max(1);
        self.weight_history_count = 0;
        self.weight_history_next = 0;
        self.latest.valid = false;
        self.latest.generation = self.generation;
        self.latest.sequence = 0;
        self.generation
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_processor_init(p: Option<&mut MaybeUninit<Processor>>) {
    if let Some(p) = p {
        p.write(Processor::default());
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_processor_new_generation(p: Option<&mut Processor>) -> u32 {
    p.map_or(0, Processor::new_generation)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_processor_process_one(
    processor: Option<&mut Processor>,
    frame: Option<&RawFrame>,
    lost: u32,
    out: Option<&mut MaybeUninit<Snapshot>>,
) -> i32 {
    let (Some(p), Some(frame)) = (processor, frame) else {
        return INVALID;
    };
    let result = p.process(frame, lost);
    if let Some(out) = out {
        out.write(p.latest);
    }
    result
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_scale_processor_process(
    p: Option<&mut Processor>,
    frames: *const RawFrame,
    count: usize,
    lost: u32,
) {
    let Some(p) = p else {
        return;
    };
    if frames.is_null() {
        return;
    }
    // The manager owns the detached input batch for the duration of this call.
    for frame in unsafe { core::slice::from_raw_parts(frames, count) } {
        p.process(frame, lost);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_processor_snapshot(
    p: Option<&Processor>,
    out: Option<&mut MaybeUninit<Snapshot>>,
) {
    if let (Some(p), Some(out)) = (p, out) {
        out.write(p.latest);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_record_event_from_frame(
    frame: Option<&RawFrame>,
    result: i32,
    sample: Option<&Snapshot>,
    event: Option<&mut MaybeUninit<Event>>,
) -> bool {
    let (Some(frame), Some(event)) = (frame, event) else {
        return false;
    };
    if let Some(value) = record(frame, result, sample) {
        event.write(value);
        return true;
    }
    false
}

fn record(frame: &RawFrame, result: i32, sample: Option<&Snapshot>) -> Option<Event> {
    if frame.received_us == 0
        || (result == VALID
            && !sample.is_some_and(|s| {
                s.valid && s.received_us == frame.received_us && s.generation == frame.generation
            }))
    {
        return None;
    }
    let mut out = Event {
        received_us: frame.received_us,
        address_type: frame.address_type,
        address: frame.address,
        generation: frame.generation,
        scale_sequence: sample.map_or(0, |s| s.sequence),
        ..Event::default()
    };
    if let (VALID, Some(s)) = (result, sample) {
        out.kind = SCALE_SAMPLE;
        out.weight_cg = s.decoded.weight_cg;
        out.filtered_weight_cg = s.filtered_weight_cg;
        out.reported_flow_cg_s = s.decoded.flow_cg_s;
        out.scale_timer_ms = s.decoded.scale_timer_ms;
        out.display_unit_code = s.decoded.display_unit_code;
        out.battery_percent = s.decoded.battery_percent;
        out.smoothing = s.decoded.smoothing;
        out.raw_byte_18 = s.decoded.raw_byte_18;
    } else {
        out.kind = SCALE_QUALITY;
        out.count = 1;
        out.reason = match result {
            STALE => SCALE_REASON_STALE_GENERATION,
            INVALID => SCALE_REASON_MALFORMED,
            _ => return None,
        };
        out.quality_flags = quality::flags(out.reason);
    }
    Some(out)
}

#[cfg(any(target_arch = "xtensa", feature = "sensor-host"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_submit_scale_quality(
    reason: u8,
    received_us: u64,
    generation: u32,
    scale_sequence: u32,
    address_type: u8,
    address: Option<&[u8; 6]>,
    request_id: u32,
    detail_status: i32,
) -> bool {
    crate::inbox::submit::scale(&Event {
        kind: SCALE_QUALITY,
        reason,
        quality_flags: quality::flags(reason),
        received_us,
        generation,
        scale_sequence,
        address_type,
        address: address.copied().unwrap_or_default(),
        count: 1,
        request_id,
        detail_status,
        ..Event::EMPTY
    })
}

impl Live {
    const EMPTY: Self = Self {
        connected: false,
        generation: 0,
        sample: Snapshot {
            valid: false,
            decoded: Decoded {
                weight_cg: 0,
                flow_cg_s: 0,
                scale_timer_ms: 0,
                display_unit_code: 0,
                battery_percent: 0,
                smoothing: 0,
                raw_byte_18: 0,
            },
            filtered_weight_cg: 0,
            received_us: 0,
            generation: 0,
            sequence: 0,
            invalid_frames: 0,
            stale_generation_frames: 0,
            lost_frames: 0,
        },
    };

    fn connected(generation: u32) -> Self {
        Self {
            connected: true,
            generation,
            sample: Snapshot {
                generation,
                ..Snapshot::default()
            },
        }
    }

    fn invalidate(&mut self) {
        self.sample.valid = false;
    }

    fn disconnect(&mut self) {
        self.connected = false;
        self.invalidate();
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_init(live: Option<&mut MaybeUninit<Live>>) {
    if let Some(live) = live {
        live.write(Live::EMPTY);
    }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_connect(live: Option<&mut MaybeUninit<Live>>, generation: u32) {
    if let Some(live) = live {
        live.write(Live::connected(generation));
    }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_invalidate(live: Option<&mut Live>) {
    if let Some(live) = live {
        live.invalidate();
    }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_disconnect(live: Option<&mut Live>) {
    if let Some(live) = live {
        live.disconnect();
    }
}
impl Live {
    fn accept(&mut self, ready: bool, sample: &Snapshot) -> bool {
        if !ready || !self.connected || self.generation != sample.generation {
            return false;
        }
        self.sample = *sample;
        true
    }

    fn snapshot(&self, ready: bool) -> Snapshot {
        let mut sample = self.sample;
        sample.valid &= self.connected && ready && sample.generation == self.generation;
        sample
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_publish(
    live: Option<&mut Live>,
    ready: bool,
    sample: Option<&Snapshot>,
) -> bool {
    let (Some(live), Some(sample)) = (live, sample) else {
        return false;
    };
    live.accept(ready, sample)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_snapshot(
    live: Option<&Live>,
    ready: bool,
    out: Option<&mut MaybeUninit<Snapshot>>,
) {
    if let (Some(live), Some(out)) = (live, out) {
        out.write(live.snapshot(ready));
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_scale_parse_advertisement(
    data: *const u8,
    len: usize,
    name: *mut u8,
    capacity: usize,
    has_service: Option<&mut MaybeUninit<bool>>,
) -> bool {
    let Some(found) = has_service else {
        return false;
    };
    if name.is_null() || capacity == 0 || (data.is_null() && len != 0) {
        return false;
    }
    let data = if len == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(data, len) }
    };
    let name = unsafe { core::slice::from_raw_parts_mut(name.cast::<MaybeUninit<u8>>(), capacity) };
    let (valid, service, bytes) = advertisement(data);
    found.write(service);
    for (out, byte) in name.iter_mut().zip(advertised_name(bytes, capacity)) {
        out.write(byte);
    }
    valid
}

fn advertised_name(bytes: &[u8], capacity: usize) -> impl Iterator<Item = u8> + '_ {
    bytes
        .iter()
        .take(capacity.saturating_sub(1))
        .map(|&b| if (0x20..=0x7e).contains(&b) { b } else { b'?' })
        .chain(core::iter::once(0))
}

// The host ABI exposes fields preceding a malformed suffix. Discovery requires a complete report.
fn advertisement(mut fields: &[u8]) -> (bool, bool, &[u8]) {
    let mut service = false;
    let mut name = &[][..];
    while let Some((&n, rest)) = fields.split_first() {
        if n == 0 {
            break;
        }
        let Some((field, next)) = rest.split_at_checked(n as usize) else {
            return (false, service, name);
        };
        let Some((&kind, value)) = field.split_first() else {
            return (false, service, name);
        };
        match kind {
            2 | 3 if value.len() % 2 == 0 => {
                service |= value.chunks_exact(2).any(|uuid| uuid == [0xfe, 0x0f]);
            }
            8 | 9 if name.is_empty() => name = value,
            _ => {}
        }
        fields = next;
    }
    (true, service, name)
}
