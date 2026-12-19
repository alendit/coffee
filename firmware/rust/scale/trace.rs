//! Bounded diagnostic capture. A reserved slot cannot be read until
//! its payload and result are committed. Storage cannot be reused while
//! a writer is copying outside the radio lock.
#![forbid(unsafe_code)]
use core::cell::{Cell, UnsafeCell};

pub(super) const CAPACITY: usize = 512;
pub(super) const PAGE: usize = 4;
const MAX_BYTES: usize = 527;
const PAGE_BYTES: usize = 512;
const ARMED: u8 = 1;
const CAPTURING: u8 = 2;
const STOPPED: u8 = 3;
const DISCONNECTED: u8 = 4;
const EXPIRED: u8 = 5;
const FULL: u8 = 6;
const TRUNCATED: u8 = 1;
const FAILED: u8 = 2;
const RESULT: u8 = 4;
const NO_PDU: u8 = 8;
const COPYING: u8 = 16;
const SHIFT: u32 = 10;

#[repr(C)]
pub(super) struct Record {
    time: Cell<u64>,
    generation: Cell<u32>,
    length: Cell<u32>,
    handle: Cell<u16>,
    cid: Cell<u16>,
    captured: Cell<u16>,
    result: Cell<i32>,
    direction: Cell<u8>,
    flags: Cell<u8>,
    pub(super) pdu: UnsafeCell<[u8; MAX_BYTES]>,
}

#[repr(C)]
#[derive(Default, Copy, Clone)]
pub(super) struct Snapshot {
    pub(super) arm_deadline_us: u64,
    pub(super) armed_at_us: u64,
    pub(super) connection_birth_at_us: u64,
    pub(super) connected_at_us: u64,
    pub(super) stopped_at_us: u64,
    pub(super) gattc_timeout_at_us: u64,
    pub(super) capture_id: u32,
    pub(super) connection_generation: u32,
    pub(super) record_count: u32,
    pub(super) dropped_packets: u32,
    pub(super) truncated_packets: u32,
    pub(super) copy_failures: u32,
    pub(super) stale_completions: u32,
    pub(super) capacity: u16,
    pub(super) connection_handle: u16,
    pub(super) disconnect_status: u16,
    pub(super) gattc_timeout_handle: u16,
    pub(super) gattc_timeout_cid: u16,
    pub(super) gattc_timeout_generation: u32,
    pub(super) gattc_timeout_status: i32,
    pub(super) terminate_result: i32,
    pub(super) state: u8,
    pub(super) gattc_timeout_opcode: u8,
    pub(super) gattc_timeout_reason: u8,
    pub(super) connection_birth_seen: bool,
    pub(super) gattc_timeout_seen: bool,
}

const _: () = {
    assert!(size_of::<Record>() == 560 && core::mem::offset_of!(Record, pdu) == 30);
    assert!(size_of::<Snapshot>() == 112);
};

pub(super) struct Trace {
    pub(super) view: Snapshot,
    allocating: bool,
    pub(super) failed: bool,
    records: &'static [Record],
    serial: u64,
    writers: u16,
}

#[repr(C)]
pub(super) struct PageStatus {
    pub(super) next: u32,
    pub(super) state: u8,
    pub(super) has_record: bool,
    pub(super) at_end: bool,
    pub(super) complete: bool,
}

pub(super) struct Packet {
    pub(super) time: u64,
    pub(super) direction: u8,
    pub(super) handle: u16,
    pub(super) generation: u32,
    pub(super) cid: u16,
}

fn increment(n: &mut u32) {
    *n = n.saturating_add(1);
}

impl Trace {
    // All trace callbacks share this preinitialized state. No callback
    // needs stack space for a temporary snapshot on first use.
    pub(super) const fn empty(view: Snapshot) -> Self {
        Self {
            view,
            allocating: false,
            failed: false,
            records: &[],
            serial: 0,
            writers: 0,
        }
    }

    pub(super) fn start(&mut self, now: u64, ms: u32) -> u32 {
        let id = self.view.capture_id.wrapping_add(1).max(1);
        if self.arm(id, now, ms) { id } else { 0 }
    }

    pub(super) fn generation(&self, handle: u16) -> u32 {
        if self.view.connection_handle == handle {
            self.view.connection_generation
        } else {
            0
        }
    }

    fn active(&self) -> bool {
        matches!(self.view.state, ARMED | CAPTURING)
    }

    pub(super) fn reserve_storage(&mut self) -> u8 {
        if !self.records.is_empty() {
            return 1;
        }
        if self.allocating {
            return 0;
        }
        self.allocating = true;
        2
    }

    pub(super) fn install(&mut self, records: &'static [Record]) -> bool {
        self.allocating = false;
        if self.active() || self.writers != 0 {
            return false;
        }
        if !self.records.is_empty() {
            return core::ptr::eq(self.records, records);
        }
        self.failed = records.is_empty() || records.len() > CAPACITY;
        if self.failed {
            return false;
        }
        self.records = records;
        self.view.capacity = records.len() as u16;
        true
    }

    pub(super) fn arm(&mut self, id: u32, now: u64, ms: u32) -> bool {
        if self.active()
            || self.writers != 0
            || self.records.is_empty()
            || id == 0
            || id == self.view.capture_id
            || self.serial >= u64::MAX >> SHIFT
            || !(1..=45000).contains(&ms)
        {
            return false;
        }
        self.serial += 1;
        self.view = Snapshot {
            capacity: self.view.capacity,
            state: ARMED,
            capture_id: id,
            armed_at_us: now,
            arm_deadline_us: now.saturating_add(u64::from(ms) * 1000),
            ..Snapshot::default()
        };
        true
    }

    fn matches(&self, h: u16, g: u32) -> bool {
        self.view.connection_handle == h && self.view.connection_generation == g
    }

    pub(super) fn connect(&mut self, h: u16, g: u32, now: u64, birth: bool) -> bool {
        let confirming = !birth
            && self.view.state == CAPTURING
            && self.view.connection_birth_seen
            && self.matches(h, g);
        if g == 0 || (!confirming && self.view.state != ARMED) || self.expire(now) {
            return false;
        }
        let s = &mut self.view;
        s.connection_handle = h;
        s.connection_generation = g;
        s.state = CAPTURING;
        if birth {
            s.connection_birth_seen = true;
            s.connection_birth_at_us = now;
        } else {
            s.connected_at_us = now;
        }
        true
    }

    fn end(&mut self, state: u8, now: u64) {
        self.view.state = state;
        self.view.stopped_at_us = now;
    }

    pub(super) fn stop(&mut self, now: u64) -> bool {
        if !self.active() {
            return false;
        }
        self.end(STOPPED, now);
        true
    }

    pub(super) fn disconnect(&mut self, now: u64, h: u16, g: u32, status: u16) -> bool {
        if self.view.state <= ARMED || !self.matches(h, g) {
            return false;
        }
        self.view.disconnect_status = status;
        if self.view.state == CAPTURING {
            self.end(DISCONNECTED, now);
        }
        true
    }

    #[cfg(any(not(target_arch = "xtensa"), feature = "ble-diagnostics"))]
    pub(super) fn expire(&mut self, now: u64) -> bool {
        if !self.active() || now < self.view.arm_deadline_us {
            return false;
        }
        self.end(EXPIRED, now);
        true
    }

    #[cfg(any(not(target_arch = "xtensa"), feature = "ble-diagnostics"))]
    pub(super) fn deadline(&self) -> Option<u64> {
        self.active().then_some(self.view.arm_deadline_us)
    }

    pub(super) fn timeout(
        &mut self,
        packet: Packet,
        opcode: u8,
        status: i32,
        reason: u8,
        result: i32,
    ) -> bool {
        if !matches!(self.view.state, CAPTURING | FULL)
            || !self.matches(packet.handle, packet.generation)
        {
            return false;
        }
        let s = &mut self.view;
        s.gattc_timeout_seen = true;
        s.gattc_timeout_at_us = packet.time;
        s.gattc_timeout_handle = packet.handle;
        s.gattc_timeout_cid = packet.cid;
        s.gattc_timeout_generation = packet.generation;
        s.gattc_timeout_opcode = opcode;
        s.gattc_timeout_status = status;
        s.gattc_timeout_reason = reason;
        s.terminate_result = result;
        true
    }

    pub(super) fn reserve(
        &mut self,
        p: Packet,
        length: usize,
        fault: Option<i32>,
    ) -> Option<(u64, &Record, u16)> {
        if self.view.state == CAPTURING && self.expire(p.time) {
            return None;
        }
        if !self.matches(p.handle, p.generation) {
            return None;
        }
        if self.view.state == FULL {
            increment(&mut self.view.dropped_packets);
        }
        if self.view.state != CAPTURING {
            return None;
        }
        let r = self.records.get(self.view.record_count as usize)?;
        self.view.record_count += 1;
        if self.view.record_count == u32::from(self.view.capacity) {
            self.end(FULL, p.time);
        }
        let cookie = (self.serial << SHIFT) | u64::from(self.view.record_count);
        r.time.set(p.time);
        r.generation.set(p.generation);
        r.handle.set(p.handle);
        r.cid.set(p.cid);
        r.direction.set(p.direction);
        r.length.set(length.min(u32::MAX as usize) as u32);
        let count = length.min(MAX_BYTES) as u16;
        r.captured.set(count);
        if let Some(result) = fault {
            r.flags.set(FAILED | NO_PDU);
            r.result.set(result);
            increment(&mut self.view.copy_failures);
        } else {
            let mut flags = RESULT;
            if length > MAX_BYTES {
                flags |= TRUNCATED;
                increment(&mut self.view.truncated_packets);
            }
            if count != 0 {
                flags |= COPYING;
                self.writers += 1;
            }
            r.flags.set(flags);
            r.result.set(i32::MIN);
        }
        Some((cookie, r, count))
    }

    fn pending(&mut self, cookie: u64, flag: u8) -> Option<&'static Record> {
        let index = (cookie & ((1 << SHIFT) - 1)) as u32;
        if cookie >> SHIFT == self.serial && index > 0 && index <= self.view.record_count {
            let r = self.records.get((index - 1) as usize)?;
            if flag == RESULT && r.flags.get() & COPYING != 0 {
                return None;
            }
            if r.flags.get() & flag != 0 {
                r.flags.set(r.flags.get() & !flag);
                return Some(r);
            }
        }
        increment(&mut self.view.stale_completions);
        None
    }

    pub(super) fn copied(&mut self, cookie: u64, ok: bool) -> bool {
        let Some(r) = self.pending(cookie, COPYING) else {
            return false;
        };
        self.writers = self.writers.saturating_sub(1);
        if !ok {
            r.captured.set(0);
            r.flags.set(r.flags.get() | FAILED);
            increment(&mut self.view.copy_failures);
        }
        true
    }

    pub(super) fn finish(&mut self, cookie: u64, result: i32) -> bool {
        let Some(r) = self.pending(cookie, RESULT) else {
            return false;
        };
        r.result.set(result);
        true
    }

    pub(super) fn page(&self, id: u32, cursor: u32, limit: usize) -> Option<&[Record]> {
        if id == 0 || id != self.view.capture_id || limit == 0 {
            return None;
        }
        let candidates = self
            .records
            .get(cursor as usize..self.view.record_count as usize)?;
        let mut bytes = 0;
        let mut count = 0;
        for r in candidates.iter().take(limit.min(PAGE)) {
            if r.flags.get() & (COPYING | RESULT) != 0 {
                break;
            }
            let n = usize::from(r.captured.get());
            if count > 0 && bytes + n > PAGE_BYTES {
                break;
            }
            count += 1;
            bytes += n;
            if bytes >= PAGE_BYTES {
                break;
            }
        }
        candidates.get(..count)
    }

    pub(super) fn read(&self, id: u32, cursor: u32) -> Option<(PageStatus, Option<&Record>)> {
        let record = self.page(id, cursor, 1)?.first();
        let next = cursor + u32::from(record.is_some());
        Some((
            PageStatus {
                next,
                state: self.view.state,
                has_record: record.is_some(),
                at_end: next == self.view.record_count,
                complete: self.complete(next),
            },
            record,
        ))
    }

    pub(super) fn complete(&self, cursor: u32) -> bool {
        self.view.record_count == cursor
            && matches!(self.view.state, STOPPED | DISCONNECTED | EXPIRED | FULL)
    }
}

pub(super) fn state_name(state: u8) -> &'static core::ffi::CStr {
    match state {
        ARMED => c"armed",
        CAPTURING => c"capturing",
        STOPPED => c"stopped",
        DISCONNECTED => c"disconnected",
        EXPIRED => c"expired",
        FULL => c"full",
        _ => c"empty",
    }
}
