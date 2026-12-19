//! Diagnostic capture drops new records on overflow. Machine events evict the
//! oldest entry instead, so a late reader sees the gap and current state.
use core::mem::MaybeUninit;

pub(crate) mod recording;
pub(crate) mod subscription;

#[unsafe(no_mangle)]
pub extern "C" fn coffee_subscription_next(
    batch: Option<&Batch>,
    filter: Option<&subscription::Filter>,
    baseline: Option<&mut subscription::Baseline>,
    cursor: Option<&mut subscription::Cursor>,
    item: Option<&mut subscription::Item>,
) -> i32 {
    let (Some(batch), Some(filter), Some(baseline), Some(cursor), Some(out)) =
        (batch, filter, baseline, cursor, item)
    else {
        return -1;
    };
    match cursor.next(batch, filter, baseline) {
        Ok(Some(event)) => {
            *out = event;
            1
        }
        Ok(None) => 0,
        Err(()) => -1,
    }
}

const CAPACITY: u8 = 32;
const BATCH: u8 = 16;

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Record {
    pub(crate) sequence: u32,
    pub(crate) direction: u8,
    pub(crate) origin: u8,
    pub(crate) flags: u8,
    pub(crate) length: u16,
    pub(crate) tx_fifo_enqueued: u16,
    pub(crate) rx_read_us: u64,
    pub(crate) tx_fifo_enqueued_us: u64,
    frame_ready_us: u64,
    rule_processed_us: u64,
    tx_lock_wait_us: u64,
    pub(crate) timing_flags: u8,
    pub(crate) bytes: [u8; 64],
    pub(crate) record_type: u8,
    control_action: u8,
    pub(crate) output_length: u8,
    pub(crate) output_bytes: [u8; 64],
    frame_id: u32,
    control_generation: u32,
    control_rule_id: u32,
    control_request_id: u32,
    control_session_id: [u8; 64],
    control_owner_count: u8,
    control_owner_ids: [u32; 8],
}

/// Fill the worker's single, zeroed record. A modified frame records both
/// directions of the transformation. An injection has no received bytes.
#[unsafe(no_mangle)]
pub extern "C" fn coffee_capture_from_control(
    record: &mut Record,
    event: &crate::control::Event,
) -> bool {
    let (length, bytes) = if event.injection {
        (event.output_length, &event.output)
    } else {
        (event.length, &event.original)
    };
    let Some(original) = bytes.get(..length as usize) else {
        return false;
    };
    let Some(output) = event.output.get(..event.output_length as usize) else {
        return false;
    };
    let Some(owners) = event
        .service_owner_ids
        .get(..event.service_owner_count as usize)
    else {
        return false;
    };
    record.direction = event.direction;
    record.origin = if event.injection { 1 } else { 2 };
    record.record_type = if event.injection { 2 } else { 1 };
    record.length = length.into();
    record.rx_read_us = if event.injection { 0 } else { event.rx_us };
    record.frame_ready_us = event.frame_ready_us;
    record.rule_processed_us = event.rule_processed_us;
    record.tx_lock_wait_us = event.tx_lock_wait_us;
    record.timing_flags = event.timing_flags;
    record.control_action = event.action;
    record.output_length = event.output_length;
    record.frame_id = event.frame_id;
    record.control_generation = event.generation;
    record.control_rule_id = event.rule_id;
    record.control_request_id = event.request_id;
    record.control_owner_count = event.service_owner_count;
    record.control_session_id = event.session_id;
    for (dst, src) in record.bytes.iter_mut().zip(original) {
        *dst = *src;
    }
    for (dst, src) in record.output_bytes.iter_mut().zip(output) {
        *dst = *src;
    }
    for (dst, src) in record.control_owner_ids.iter_mut().zip(owners) {
        *dst = *src;
    }
    true
}

#[repr(C)]
pub struct CaptureRing {
    records: [Record; CAPACITY as usize],
    head: u8,
    tail: u8,
    count: u8,
    dropped: u32,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Event {
    sequence: u32,
    frame_id: u32,
    kind: u8,
    direction: u8,
    action: u8,
    capture_flags: u8,
    length: u8,
    output_length: u8,
    tx_fifo_enqueued: u16,
    lost: u32,
    rx_us: u64,
    tx_fifo_enqueued_us: u64,
    frame_ready_us: u64,
    rule_processed_us: u64,
    tx_lock_wait_us: u64,
    timing_flags: u8,
    original: [u8; 64],
    output: [u8; 64],
    owner_count: u8,
    owner_ids: [u32; 8],
}

#[repr(C)]
pub struct Batch {
    count: u8,
    newest_sequence: u32,
    lost: u32,
    records: [Event; BATCH as usize],
}

#[repr(C)]
pub struct EventRing {
    records: [Event; CAPACITY as usize],
    head: u8,
    count: u8,
    sequence: u32,
    lost: u32,
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_capture_ring_push(
    ring: Option<&mut CaptureRing>,
    record: Option<&Record>,
) -> bool {
    let (Some(r), Some(record)) = (ring, record) else {
        return false;
    };
    if r.count >= CAPACITY {
        r.dropped = r.dropped.saturating_add(1);
        return false;
    }
    r.records[(r.tail % CAPACITY) as usize] = *record;
    r.tail = r.tail.wrapping_add(1) % CAPACITY;
    r.count += 1;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_capture_ring_pop(
    ring: Option<&mut CaptureRing>,
    record: Option<&mut MaybeUninit<Record>>,
) -> bool {
    let (Some(r), Some(record)) = (ring, record) else {
        return false;
    };
    if r.count == 0 {
        return false;
    }
    record.write(r.records[(r.head % CAPACITY) as usize]);
    r.head = r.head.wrapping_add(1) % CAPACITY;
    r.count -= 1;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_machine_event_ring_push(
    ring: Option<&mut EventRing>,
    event: Option<&Event>,
) -> bool {
    let Some(r) = ring else {
        return false;
    };
    let Some(event) = event.filter(|_| r.sequence != u32::MAX) else {
        r.lost = r.lost.saturating_add(1);
        return false;
    };
    let slot = r.head.wrapping_add(r.count) % CAPACITY;
    if r.count >= CAPACITY {
        r.head = r.head.wrapping_add(1) % CAPACITY;
        r.lost = r.lost.saturating_add(1);
    } else {
        r.count += 1;
    }
    r.sequence += 1;
    let out = &mut r.records[slot as usize];
    *out = *event;
    out.sequence = r.sequence;
    if out.frame_id == 0 && out.kind == 0 {
        out.frame_id = r.sequence;
    }
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_machine_event_ring_read(
    ring: Option<&EventRing>,
    after: u32,
    limit: u8,
    batch: Option<&mut MaybeUninit<Batch>>,
) -> bool {
    let (Some(r), Some(batch)) = (ring, batch) else {
        return false;
    };
    if limit > BATCH {
        return false;
    }
    // In-place initialization also covers empty reads and unused output slots.
    let out = unsafe {
        batch.as_mut_ptr().write_bytes(0, 1);
        batch.assume_init_mut()
    };
    out.newest_sequence = r.sequence;
    if r.count == 0 {
        return true;
    }
    let oldest = r.records[(r.head % CAPACITY) as usize].sequence;
    out.lost = oldest.saturating_sub(after).saturating_sub(1);
    for i in 0..r.count.min(CAPACITY) {
        if out.count >= limit {
            break;
        }
        let slot = r.head.wrapping_add(i) % CAPACITY;
        let event = &r.records[slot as usize];
        if event.sequence > after {
            out.records[(out.count % BATCH) as usize] = *event;
            out.count += 1;
        }
    }
    true
}
mod json;

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_capture_record_jsonl(
    record: Option<&Record>,
    runtime: *const u8,
    profile: *const u8,
    firmware: *const u8,
    transport: *const u8,
    line: *mut MaybeUninit<u8>,
    capacity: usize,
) -> usize {
    let Some(r) = record else {
        return 0;
    };
    if line.is_null() || capacity > isize::MAX as usize {
        return 0;
    }
    let mut fields = [&[][..]; 4];
    for (out, ptr) in fields
        .iter_mut()
        .zip([runtime, profile, firmware, transport])
    {
        if ptr.is_null() {
            return 0;
        }
        *out = unsafe { core::ffi::CStr::from_ptr(ptr.cast()) }.to_bytes();
    }
    r.jsonl(fields, unsafe {
        core::slice::from_raw_parts_mut(line, capacity)
    })
    .unwrap_or_default()
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_debug_json(
    page: &crate::snapshots::DebugPage,
    id: &[u8; 33],
    offset: u32,
    dest: *mut MaybeUninit<u8>,
    capacity: usize,
) -> usize {
    if dest.is_null() || capacity > isize::MAX as usize {
        return 0;
    }
    // The query owner reserves an exclusive output region separate from its inputs.
    page.json(id, offset, unsafe {
        core::slice::from_raw_parts_mut(dest, capacity)
    })
    .unwrap_or_default()
}

#[cfg(test)]
mod storage_tests {
    use super::*;
    #[test]
    fn debug_records_respect_capacity() {
        let mut page = crate::snapshots::DebugPage::EMPTY;
        page.count = 1;
        page.next_offset = 8;
        page.eof = 1;
        page.records[0].sequence = u64::MAX;
        page.records[0].at_us = 987654;
        page.records[0].kind = 2;
        page.records[0].format_version = 1;
        page.records[0].payload_length = 2;
        page.records[0].payload[..2].copy_from_slice(&[0x0f, 0xae]);
        let mut id = [0; 33];
        id[..2].copy_from_slice(b"id");
        let value = br#"{"shot_id":"id","offset":7,"next_offset":8,"eof":true,"records":[{"sequence":18446744073709551615,"at_us":987654,"kind":2,"version":1,"payload_hex":"0fae"}]}"#;
        for cap in 0..=value.len() + 1 {
            let mut out = [0x55_u8; 256];
            let size = unsafe { coffee_debug_json(&page, &id, 7, out.as_mut_ptr().cast(), cap) };
            assert!(out[cap..].iter().all(|&b| b == 0x55));
            if cap <= value.len() {
                assert_eq!(size, 0);
            } else {
                assert_eq!(size, value.len());
                assert_eq!(&out[..size], value);
                assert_eq!(out[size], 0);
            }
        }
    }
}
