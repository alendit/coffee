//! Boot-lifetime BLE diagnostics. A failed termination attempt is visible
//! in history but cannot displace an accepted request for a different link.
#![forbid(unsafe_code)]
use core::{ffi::CStr, mem::MaybeUninit};

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Receive {
    all: u32,
    notify: u32,
    indicate: u32,
    multi_notify: u32,
    gatt_response: u32,
    other: u32,
    notify_pullup_failures: u32,
    last_connection_handle: u16,
    last_opcode: u8,
    last_bucket: u8,
    notify_pullup_connection_handle: u16,
    notify_pullup_result: i32,
}

impl Receive {
    pub fn dispatch(&mut self, handle: u16, opcode: u8) {
        self.all = self.all.saturating_add(1);
        self.last_connection_handle = handle;
        self.last_opcode = opcode;
        let (bucket, count) = match opcode {
            0x1b => (1, &mut self.notify),
            0x1d => (2, &mut self.indicate),
            0x23 => (3, &mut self.multi_notify),
            0x01 | 0x03 | 0x05 | 0x07 | 0x09 | 0x0b | 0x0d | 0x0f | 0x11 | 0x13 | 0x17 | 0x19
            | 0x1e | 0x21 => (4, &mut self.gatt_response),
            _ => (0, &mut self.other),
        };
        *count = count.saturating_add(1);
        self.last_bucket = bucket;
    }

    pub fn failed(&mut self, handle: u16, result: i32) {
        self.notify_pullup_failures = self.notify_pullup_failures.saturating_add(1);
        self.notify_pullup_connection_handle = handle;
        self.notify_pullup_result = result;
    }
}

const CAPACITY: usize = 16;
const ATTEMPT: u8 = 6;
pub(super) const FAILURE: u8 = 7;
pub(super) const DISCONNECT: u8 = 8;
#[cfg(any(not(target_arch = "xtensa"), feature = "ble-diagnostics"))]
const MATCHED: u8 = 1 << 3;

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Event {
    time_us: u64,
    sequence: u32,
    generation: u32,
    status: i32,
    cause_sequence: u32,
    handle: u16,
    kind: u8,
    origin: u8,
    reason: u8,
    correlated_origin: u8,
    correlated_reason: u8,
    flags: u8,
    // Preserve the C union without reading any unused bytes.
    data: MaybeUninit<[u16; 8]>,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(super) struct Status {
    overwritten: u32,
    next_sequence: u32,
    pending_sequence: u32,
    pending_generation: u32,
    pending_handle: u16,
    count: u8,
    pending_origin: u8,
    pending_reason: u8,
    pending_active: bool,
}

#[repr(C)]
pub(super) struct Snapshot {
    pub events: [Event; CAPACITY],
    pub status: Status,
}

const _: () = assert!(
    size_of::<Event>() == 48
        && size_of::<Snapshot>() == 792
        && size_of::<Receive>() == 40
        && size_of::<History>() <= 832
);

pub(super) struct History {
    pub view: Snapshot,
    next: u8,
}

impl History {
    pub fn reset(&mut self) {
        self.view.status = Status::default();
        self.next = 0;
    }

    pub fn record(&mut self, mut event: Event) -> u32 {
        let s = &mut self.view.status;
        s.next_sequence = s.next_sequence.wrapping_add(1).max(1);
        event.sequence = s.next_sequence;
        self.view.events[usize::from(self.next) % CAPACITY] = event;
        self.next = (self.next + 1) % CAPACITY as u8;
        if s.count < CAPACITY as u8 {
            s.count += 1;
        } else {
            s.overwritten = s.overwritten.saturating_add(1);
        }
        s.next_sequence
    }

    pub fn terminate(
        &mut self,
        time_us: u64,
        handle: u16,
        generation: u32,
        origin: u8,
        reason: u8,
        status: i32,
    ) {
        let sequence = self.record(Event {
            time_us,
            handle,
            generation,
            kind: ATTEMPT,
            origin,
            reason,
            status,
            sequence: 0,
            cause_sequence: 0,
            correlated_origin: 0,
            correlated_reason: 0,
            flags: 0,
            data: MaybeUninit::new([0; 8]),
        });
        if status == 0 {
            let s = &mut self.view.status;
            s.pending_sequence = sequence;
            s.pending_generation = generation;
            s.pending_handle = handle;
            s.pending_origin = origin;
            s.pending_reason = reason;
            s.pending_active = true;
        }
    }

    #[cfg(any(not(target_arch = "xtensa"), feature = "ble-diagnostics"))]
    pub fn complete(&mut self, kind: u8, time_us: u64, handle: u16, generation: u32, status: i32) {
        let mut event = Event {
            time_us,
            handle,
            generation,
            kind,
            status,
            origin: 0,
            reason: 0,
            sequence: 0,
            cause_sequence: 0,
            correlated_origin: 0,
            correlated_reason: 0,
            flags: 0,
            data: MaybeUninit::new([0; 8]),
        };
        let s = &mut self.view.status;
        if s.pending_active && s.pending_handle == handle && s.pending_generation == generation {
            event.flags |= MATCHED;
            event.cause_sequence = s.pending_sequence;
            event.correlated_origin = s.pending_origin;
            event.correlated_reason = s.pending_reason;
            s.pending_active = false;
        }
        self.record(event);
    }
}

impl Snapshot {
    // At most 16 events. Sort only after releasing the radio lock.
    pub fn sort(&mut self) {
        for index in 1..usize::from(self.status.count).min(CAPACITY) {
            let event = self.events[index];
            let mut pos = index;
            while pos > 0 {
                let previous = self.events[pos - 1];
                if (previous.time_us, previous.sequence) <= (event.time_us, event.sequence) {
                    break;
                }
                self.events[pos] = previous;
                pos -= 1;
            }
            self.events[pos] = event;
        }
    }
}

pub(super) fn bucket(value: u8) -> &'static CStr {
    match value {
        1 => c"notify",
        2 => c"indicate",
        3 => c"multi_notify",
        4 => c"gatt_response",
        _ => c"other",
    }
}

pub(super) fn kind(value: u8) -> &'static CStr {
    match value {
        1 => c"connect",
        2 => c"conn_update_request",
        3 => c"l2cap_update_request",
        4 => c"conn_update",
        5 => c"encryption_change",
        ATTEMPT => c"terminate_attempt",
        FAILURE => c"terminate_failure",
        DISCONNECT => c"disconnect",
        _ => c"unknown",
    }
}

pub(super) fn origin(value: u8) -> &'static CStr {
    match value {
        0 => c"none",
        1 => c"reconnect_error",
        2 => c"manual_scan",
        3 => c"select",
        _ => c"unknown",
    }
}
