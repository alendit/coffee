//! Bookoo BLE advertisements, notification handoff, filtering and live state.
use core::mem::MaybeUninit;

mod gatt;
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
#[repr(C)]
pub struct Live {
    connected: bool,
    generation: u32,
    sample: Snapshot,
}

#[derive(Default, Clone, Copy)]
#[repr(C)]
pub struct Handoff {
    frames: [RawFrame; CAPACITY],
    head: u32,
    tail: u32,
    lost_frames: u32,
    unreported_lost_first_us: u64,
    unreported_lost_last_us: u64,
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

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_handoff_init(handoff: Option<&mut MaybeUninit<Handoff>>) {
    if let Some(h) = handoff {
        // Initialize the ring in its owner's allocation, never on this task's stack.
        unsafe { h.as_mut_ptr().write_bytes(0, 1) };
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_scale_handoff_push(
    handoff: Option<&mut Handoff>,
    bytes: *const u8,
    len: usize,
    received_us: u64,
    generation: u32,
    address_type: u8,
    address: Option<&[u8; 6]>,
) -> bool {
    let Some(h) = handoff else {
        return false;
    };
    if h.head.wrapping_sub(h.tail) >= CAPACITY as u32 {
        h.lost_frames = h.lost_frames.wrapping_add(1);
        if h.unreported_lost_first_us == 0 {
            h.unreported_lost_first_us = received_us;
        }
        h.unreported_lost_last_us = received_us;
        return false;
    }
    let frame = &mut h.frames[h.head as usize % CAPACITY];
    *frame = RawFrame {
        length: len.min(255) as u8,
        address_type,
        address: address.copied().unwrap_or_default(),
        received_us,
        generation,
        ..RawFrame::default()
    };
    if !bytes.is_null() && len <= FRAME_BYTES {
        // A short frame is kept as received so the consumer can report malformed data.
        unsafe { core::ptr::copy_nonoverlapping(bytes, frame.bytes.as_mut_ptr(), len) };
    }
    h.head = h.head.wrapping_add(1);
    true
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_scale_handoff_take(
    handoff: Option<&mut Handoff>,
    frames: *mut RawFrame,
    maximum: usize,
    lost: Option<&mut MaybeUninit<u32>>,
    first: Option<&mut MaybeUninit<u64>>,
    last: Option<&mut MaybeUninit<u64>>,
) -> usize {
    let Some(h) = handoff else {
        return 0;
    };
    if frames.is_null() && maximum != 0 {
        return 0;
    }
    let count = (h.head.wrapping_sub(h.tail) as usize)
        .min(maximum)
        .min(CAPACITY);
    for i in 0..count {
        // The caller supplies maximum disjoint output slots. Only write the returned prefix.
        unsafe { frames.add(i).write(h.frames[h.tail as usize % CAPACITY]) };
        h.tail = h.tail.wrapping_add(1);
    }
    if let Some(p) = lost {
        p.write(h.lost_frames);
    }
    if let Some(p) = first {
        p.write(h.unreported_lost_first_us);
    }
    if let Some(p) = last {
        p.write(h.unreported_lost_last_us);
    }
    h.unreported_lost_first_us = 0;
    h.unreported_lost_last_us = 0;
    count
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

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_init(live: Option<&mut MaybeUninit<Live>>) {
    if let Some(live) = live {
        live.write(Live::default());
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_connect(live: Option<&mut MaybeUninit<Live>>, generation: u32) {
    if let Some(live) = live {
        live.write(Live {
            connected: true,
            generation,
            sample: Snapshot {
                generation,
                ..Snapshot::default()
            },
        });
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_invalidate(live: Option<&mut Live>) {
    if let Some(live) = live {
        live.sample.valid = false;
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_live_disconnect(live: Option<&mut Live>) {
    if let Some(live) = live {
        live.connected = false;
        live.sample.valid = false;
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
    let found = found.write(false);
    // Name is an output buffer, so initialize only the prefix that will be read.
    unsafe { name.write(0) };
    let mut named = false;
    let mut fields = if len == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(data, len) }
    };
    while let Some((&n, rest)) = fields.split_first() {
        if n == 0 {
            break;
        }
        let Some((field, next)) = rest.split_at_checked(n as usize) else {
            return false;
        };
        let Some((&kind, value)) = field.split_first() else {
            return false;
        };
        match kind {
            2 | 3 if value.len() % 2 == 0 => {
                *found |= value.chunks_exact(2).any(|uuid| uuid == [0xfe, 0x0f]);
            }
            8 | 9 if !named => {
                let count = value.len().min(capacity - 1);
                for (i, &byte) in value.iter().take(count).enumerate() {
                    let ascii = if (0x20..=0x7e).contains(&byte) {
                        byte
                    } else {
                        b'?'
                    };
                    // count leaves one byte for the trailing NUL.
                    unsafe { name.add(i).write(ascii) };
                }
                unsafe { name.add(count).write(0) };
                named = count != 0;
            }
            _ => {}
        }
        fields = next;
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn handoff_wraps_without_overwriting_older_notifications() {
        let mut h = Handoff {
            head: u32::MAX - 2,
            tail: u32::MAX - 2,
            ..Handoff::default()
        };
        for time in 1..=10 {
            let accepted = unsafe {
                coffee_scale_handoff_push(Some(&mut h), core::ptr::null(), 0, time, 12, 0, None)
            };
            assert_eq!(accepted, time <= 8);
        }
        let mut frames = [RawFrame::default(); 8];
        let (mut first, mut last) = (MaybeUninit::uninit(), MaybeUninit::uninit());
        for (start, interval) in [(1, (9, 10)), (5, (0, 0))] {
            let count = unsafe {
                coffee_scale_handoff_take(
                    Some(&mut h),
                    frames.as_mut_ptr(),
                    4,
                    None,
                    Some(&mut first),
                    Some(&mut last),
                )
            };
            assert_eq!(count, 4);
            for (i, frame) in frames[..count].iter().enumerate() {
                assert_eq!(frame.received_us, start + i as u64);
            }
            assert_eq!(
                unsafe { (first.assume_init(), last.assume_init()) },
                interval
            );
        }
    }
}
