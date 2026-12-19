//! Phase observation, bounded event delivery and single-flight Bookoo timer.
use core::{ffi::c_char, mem::MaybeUninit};

const SHOT_START: u8 = 1;
const NORMAL_BREW: u8 = 2;
const END: u8 = 3;
const START_READY: u8 = 1;
const RESET: u8 = 1;
const START: u8 = 2;
const STOP: u8 = 3;
const QUEUED: u8 = 1;
const SUBMITTED: u8 = 2;
const WRITTEN: u8 = 3;
const WRITE_ERROR: u8 = 4;
const WRITE_UNKNOWN: u8 = 5;
const RUNNING: u8 = 3;
const STOP_QUEUED: u8 = 4;
const STOP_SUBMITTED: u8 = 5;
const COMPLETE: u8 = 6;
const SKIPPED: u8 = 7;
const ERROR: u8 = 8;
const UNKNOWN: u8 = 9;
const WAITING: u8 = 10;
const NOT_READY: u8 = 1;
const LATE: u8 = 2;
const INVALID: u8 = 4;
const ENDED_EARLY: u8 = 5;
const TRANSPORT_ERROR: u8 = 6;
const DISCONNECT: u8 = 7;
const TIMEOUT: u8 = 8;

type Id = [u8; 33];

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Event {
    phase: u8,
    flags: u8,
    reserved: [u8; 2],
    epoch: u32,
    shot_start: u64,
    boundary: u64,
    at: u64,
    id: Id,
}

#[repr(C)]
pub struct Observer {
    epoch: u32,
    shot_start: u64,
    phase_start: u64,
    active: u8,
    reset_sent: u8,
    started: u8,
    ended: u8,
    provisional: u8,
    id: Id,
}

#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Queue {
    events: [Event; 8],
    head: u8,
    tail: u8,
    count: u8,
    dropped: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Status {
    state: u8,
    last: u8,
    reset: u8,
    start: u8,
    stop: u8,
    reason: u8,
    epoch: u32,
    generation: u32,
    request: u32,
    transport: i32,
    boundary: u64,
    at: u64,
    end: u64,
    submitted: u64,
    completed: u64,
    id: Id,
}

#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Owner {
    status: Status,
    active: u8,
    ended: u8,
    may_have_started: u8,
    inflight: u8,
    address_type: u8,
    address: [u8; 6],
    deadline: u64,
    shot_start: u64,
    next_id: u32,
}

const _: () = {
    assert!(size_of::<Event>() == 72);
    assert!(size_of::<Observer>() == 64);
    assert!(size_of::<Queue>() <= 584 && align_of::<Queue>() <= 8);
    assert!(size_of::<Status>() == 104);
    assert!(size_of::<Owner>() <= 144 && align_of::<Owner>() <= 8);
};

fn name(id: &Id) -> Option<&[u8]> {
    let n = id.iter().position(|&b| b == 0)?;
    if n == 0 {
        return None;
    }
    id.get(..n)
}

impl Event {
    fn valid(&self) -> bool {
        (SHOT_START..=END).contains(&self.phase)
            && (self.flags == 0 || (self.flags == START_READY && self.phase == SHOT_START))
            && self.shot_start != 0
            && self.at >= self.shot_start
            && (self.boundary == 0 || (self.shot_start..=self.at).contains(&self.boundary))
            && name(&self.id).is_some()
    }
}

// Read only through the terminating byte. Some C callers pass a short string.
unsafe fn shot_id(ptr: *const u8) -> Option<Id> {
    if ptr.is_null() {
        return None;
    }
    let mut id = [0; 33];
    for (i, dst) in id.iter_mut().enumerate() {
        let byte = unsafe { *ptr.add(i) };
        if byte == 0 {
            return (i != 0).then_some(id);
        }
        *dst = byte;
    }
    None
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_bookoo_timer_phase_observe(
    observer: Option<&mut Observer>,
    ptr: *const u8,
    epoch: u32,
    live: bool,
    pending: bool,
    observed: u64,
    shot_start: u64,
    preinfusion: bool,
    failure: u8,
    has_normal: bool,
    normal: u64,
    has_end: bool,
    end: u64,
    qualified: bool,
    out: Option<&mut MaybeUninit<Event>>,
) -> bool {
    let Some(out) = out else { return false };
    // The C contract clears even an output with no event.
    let event = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    let Some(o) = observer else { return false };
    let Some(id) = (unsafe { shot_id(ptr) }) else {
        return false;
    };
    if shot_start == 0 {
        return false;
    }
    if o.active == 0 || o.epoch != epoch || o.shot_start != shot_start || name(&o.id) != name(&id) {
        *o = Observer {
            epoch,
            shot_start,
            phase_start: 0,
            active: 1,
            reset_sent: 0,
            started: 0,
            ended: 0,
            provisional: 0,
            id,
        };
    }
    if pending {
        o.provisional = 1;
    }
    if o.ended != 0 {
        return false;
    }
    let normal_ready = failure == 0 && has_normal && (shot_start..=observed).contains(&normal);
    if has_end && end != 0 {
        o.ended = 1;
        if o.reset_sent == 0 || (o.started != 0 && end < o.phase_start) {
            return false;
        }
        event.phase = END;
        event.boundary = end;
        event.at = end;
    } else if live && o.reset_sent == 0 {
        if pending || observed == 0 || (o.provisional == 0 && !qualified) {
            return false;
        }
        o.reset_sent = 1;
        event.phase = SHOT_START;
        event.boundary = shot_start;
        event.at = observed.max(shot_start);
        if !preinfusion || normal_ready {
            event.flags = START_READY;
            if preinfusion {
                event.boundary = normal;
            }
            o.started = 1;
            o.phase_start = event.at;
        }
    } else if live && o.started == 0 && preinfusion && normal_ready {
        o.started = 1;
        o.phase_start = observed;
        event.phase = NORMAL_BREW;
        event.boundary = normal;
        event.at = observed;
    } else {
        return false;
    }
    event.epoch = epoch;
    event.shot_start = shot_start;
    event.id = o.id;
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_event_queue_init(out: Option<&mut MaybeUninit<Queue>>) {
    if let Some(q) = out {
        unsafe { q.as_mut_ptr().write_bytes(0, 1) }
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_event_queue_push(
    q: Option<&mut Queue>,
    event: Option<&Event>,
) -> bool {
    let Some(q) = q else { return false };
    if let (Some(e), Some(slot)) = (
        event.filter(|e| q.count < 8 && e.valid()),
        q.events.get_mut(q.tail as usize),
    ) {
        *slot = *e;
        q.tail = (q.tail + 1) % 8;
        q.count += 1;
        return true;
    }
    q.dropped = q.dropped.wrapping_add(1);
    false
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_event_queue_pop(
    q: Option<&mut Queue>,
    out: Option<&mut MaybeUninit<Event>>,
) -> bool {
    let (Some(q), Some(out)) = (q, out) else {
        return false;
    };
    let Some(event) = q.pop() else {
        return false;
    };
    out.write(event);
    true
}

impl Queue {
    fn pop(&mut self) -> Option<Event> {
        if self.count == 0 {
            return None;
        }
        let slot = self.events.get_mut(self.head as usize)?;
        let event = *slot;
        *slot = Event {
            phase: 0,
            flags: 0,
            reserved: [0; 2],
            epoch: 0,
            shot_start: 0,
            boundary: 0,
            at: 0,
            id: [0; 33],
        };
        self.head = (self.head + 1) % 8;
        self.count -= 1;
        Some(event)
    }
}

fn deadline(now: u64, timeout: u64) -> u64 {
    if timeout == 0 {
        return 0;
    }
    now.checked_add(timeout).unwrap_or(0)
}

impl Owner {
    pub(super) fn wake_deadline(&self) -> u64 {
        if self.deadline == 0 {
            u64::MAX
        } else {
            self.deadline
        }
    }

    fn record(&mut self, event: &Event) {
        // All fields use integer representations. Zero denotes no request.
        unsafe { core::ptr::write_bytes(&mut self.status, 0, 1) }
        self.status.epoch = event.epoch;
        self.status.boundary = if event.phase == SHOT_START {
            event.shot_start
        } else {
            event.boundary
        };
        self.status.at = event.at;
        self.status.id = event.id;
    }

    fn accepts(&self, event: &Event) -> bool {
        self.active != 0
            && self.ended == 0
            && self.status.epoch == event.epoch
            && event.at >= self.status.at
            && event.valid()
            && name(&self.status.id) == name(&event.id)
    }

    fn terminal(&mut self, state: u8, reason: u8, transport: i32) {
        self.status.state = state;
        self.status.reason = reason;
        self.status.transport = transport;
        self.active = 0;
        self.inflight = 0;
        self.deadline = 0;
    }

    fn set_command(&mut self, cmd: u8, state: u8) {
        match cmd {
            RESET => self.status.reset = state,
            START => self.status.start = state,
            STOP => self.status.stop = state,
            _ => (),
        }
    }

    fn queue_stop(&mut self) {
        self.status.stop = QUEUED;
        self.status.state = STOP_QUEUED;
    }

    fn start_uncertain_or_written(&self) -> bool {
        self.may_have_started != 0 || matches!(self.status.start, WRITTEN | WRITE_UNKNOWN)
    }

    fn next(&self) -> u8 {
        if self.active == 0 || self.inflight != 0 {
            return 0;
        }
        if self.ended != 0 {
            return if self.status.stop == QUEUED { STOP } else { 0 };
        }
        if self.status.reset == QUEUED {
            return RESET;
        }
        if self.status.reset == WRITTEN && self.status.start == QUEUED {
            START
        } else {
            0
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_owner_init(out: Option<&mut MaybeUninit<Owner>>) {
    if let Some(o) = out {
        unsafe { o.as_mut_ptr().write_bytes(0, 1) }
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_skip(
    owner: Option<&mut Owner>,
    event: Option<&Event>,
    reason: u8,
) {
    let (Some(o), Some(e)) = (owner, event) else {
        return;
    };
    if o.active != 0 || !e.valid() {
        return;
    }
    o.record(e);
    o.status.state = SKIPPED;
    o.status.reason = reason;
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_begin(
    owner: Option<&mut Owner>,
    event: Option<&Event>,
    ready: u64,
    generation: u32,
    kind: u8,
    address: Option<&[u8; 6]>,
    now: u64,
    timeout: u64,
) -> bool {
    let (Some(o), Some(e)) = (owner, event) else {
        return false;
    };
    if o.active != 0 || !e.valid() {
        return false;
    }
    let reason = if e.phase != SHOT_START {
        INVALID
    } else if ready > e.shot_start {
        LATE
    } else if ready == 0 || generation == 0 {
        NOT_READY
    } else {
        0
    };
    let Some(address) = address.filter(|_| reason == 0) else {
        coffee_bookoo_timer_skip(
            Some(o),
            Some(e),
            if reason == 0 { NOT_READY } else { reason },
        );
        return false;
    };
    let next = o.next_id;
    unsafe { core::ptr::write_bytes(o, 0, 1) }
    o.next_id = next;
    o.record(e);
    o.status.state = QUEUED;
    o.status.reset = QUEUED;
    o.active = 1;
    o.address_type = kind;
    o.address = *address;
    o.shot_start = e.shot_start;
    o.status.generation = generation;
    o.deadline = deadline(now, timeout);
    true
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_start(
    owner: Option<&mut Owner>,
    event: Option<&Event>,
) -> bool {
    let (Some(o), Some(e)) = (owner, event) else {
        return false;
    };
    if !o.accepts(e)
        || o.status.start != 0
        || !matches!(o.status.reset, QUEUED | SUBMITTED | WRITTEN)
        || !(e.phase == NORMAL_BREW || (e.phase == SHOT_START && e.flags == START_READY))
        || e.boundary < o.shot_start
        || e.at < e.boundary
    {
        return false;
    }
    o.status.boundary = e.boundary;
    o.status.at = e.at;
    o.status.start = QUEUED;
    if o.inflight == 0 {
        o.status.state = QUEUED
    }
    true
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_end(
    owner: Option<&mut Owner>,
    event: Option<&Event>,
    now: u64,
    timeout: u64,
) -> bool {
    let (Some(o), Some(e)) = (owner, event) else {
        return false;
    };
    if e.phase != END || !o.accepts(e) {
        return false;
    }
    o.ended = 1;
    o.status.end = e.at;
    if matches!(o.inflight, 0 | RESET) && o.status.start == QUEUED {
        o.status.start = 0;
    }
    if o.inflight != 0 {
        return true;
    }
    if o.start_uncertain_or_written() {
        o.queue_stop();
        if o.deadline == 0 {
            o.deadline = deadline(now, timeout);
        }
    } else if o.status.start == WRITE_ERROR {
        o.terminal(ERROR, o.status.reason, o.status.transport);
    } else {
        o.terminal(COMPLETE, ENDED_EARLY, 0);
    }
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_next_command(owner: Option<&Owner>) -> u8 {
    owner.map_or(0, Owner::next)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_mark_submitted(
    owner: Option<&mut Owner>,
    cmd: u8,
    now: u64,
    timeout: u64,
) -> bool {
    let Some(o) = owner else { return false };
    if cmd == 0 || o.next() != cmd {
        return false;
    }
    o.set_command(cmd, SUBMITTED);
    o.inflight = cmd;
    o.status.last = cmd;
    o.next_id = o.next_id.wrapping_add(1).max(1);
    o.status.request = o.next_id;
    o.status.state = if cmd == STOP {
        STOP_SUBMITTED
    } else {
        SUBMITTED
    };
    o.status.submitted = now;
    o.status.completed = 0;
    o.status.transport = 0;
    o.deadline = deadline(now, timeout);
    true
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_complete(
    owner: Option<&mut Owner>,
    cmd: u8,
    status: i32,
    now: u64,
) -> bool {
    let Some(o) = owner else { return false };
    if o.active == 0 || o.inflight != cmd || !(RESET..=STOP).contains(&cmd) {
        return false;
    }
    o.inflight = 0;
    o.deadline = 0;
    o.status.transport = status;
    o.status.completed = now;
    if status != 0 {
        if cmd == RESET {
            o.status.start = 0;
        }
        o.status.reason = TRANSPORT_ERROR;
        if status > 0 {
            o.set_command(cmd, WRITE_ERROR);
            o.status.state = ERROR;
            o.active = 0;
        } else {
            // An uncertain start can still require a stop on this connection.
            o.set_command(cmd, WRITE_UNKNOWN);
            o.status.state = UNKNOWN;
            if cmd == START {
                o.may_have_started = 1;
                if o.ended != 0 {
                    o.queue_stop();
                }
            } else {
                o.active = 0;
            }
        }
        return true;
    }
    o.status.reason = 0;
    o.set_command(cmd, WRITTEN);
    match cmd {
        RESET if o.ended != 0 => {
            o.status.start = 0;
            o.terminal(COMPLETE, ENDED_EARLY, 0);
        }
        RESET => {
            o.status.state = if o.status.start == QUEUED {
                QUEUED
            } else {
                WAITING
            }
        }
        START => {
            o.may_have_started = 1;
            if o.ended != 0 {
                o.queue_stop();
            } else {
                o.status.state = RUNNING;
            }
        }
        _ => o.terminal(COMPLETE, 0, 0),
    }
    true
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_expire(owner: Option<&mut Owner>, now: u64) -> bool {
    let Some(o) = owner else { return false };
    if o.active == 0 || o.deadline == 0 || now < o.deadline {
        return false;
    }
    let cmd = if o.inflight != 0 {
        o.inflight
    } else {
        o.next()
    };
    let uncertain = o.inflight != 0 || o.start_uncertain_or_written();
    o.set_command(
        cmd,
        if uncertain {
            WRITE_UNKNOWN
        } else {
            WRITE_ERROR
        },
    );
    if cmd == RESET {
        o.status.start = 0;
    }
    o.terminal(if uncertain { UNKNOWN } else { ERROR }, TIMEOUT, -1);
    true
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_connection_lost(
    owner: Option<&mut Owner>,
    generation: u32,
    status: i32,
) {
    let Some(o) = owner else { return };
    if o.active == 0 || generation == 0 || o.status.generation != generation {
        return;
    }
    o.set_command(o.inflight, WRITE_UNKNOWN);
    if o.inflight == RESET {
        o.status.start = 0;
    }
    o.terminal(UNKNOWN, DISCONNECT, status);
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_link_matches(
    owner: Option<&Owner>,
    generation: u32,
    kind: u8,
    address: Option<&[u8; 6]>,
) -> bool {
    owner.is_some_and(|o| {
        o.active != 0
            && o.status.generation == generation
            && o.address_type == kind
            && address == Some(&o.address)
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_is_active(owner: Option<&Owner>) -> bool {
    owner.is_some_and(|o| o.active != 0)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_write_pending(owner: Option<&Owner>) -> bool {
    owner.is_some_and(|o| o.inflight != 0)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_bookoo_timer_deadline_us(owner: Option<&Owner>) -> u64 {
    owner.map_or(0, |o| o.deadline)
}

fn payload_for(cmd: u8) -> Option<[u8; 6]> {
    let op = match cmd {
        RESET => 6,
        START => 4,
        STOP => 5,
        _ => return None,
    };
    Some([3, 10, op, 0, 0, 3 ^ 10 ^ op])
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_command_payload(
    cmd: u8,
    out: Option<&mut MaybeUninit<[u8; 6]>>,
) -> bool {
    let (Some(out), Some(bytes)) = (out, payload_for(cmd)) else {
        return false;
    };
    out.write(bytes);
    true
}

// The manager and telemetry producer serialize these short operations under
// owner_mux. Neither the queue nor a mutable command escapes the lock.
#[repr(C)]
pub struct Link {
    pub(super) ready_us: u64,
    pub(super) generation: u32,
    pub(super) kind: u8,
    pub(super) address: [u8; 6],
    pub(super) ready: bool,
}

pub(super) mod adapter;

fn admit(
    owner: &mut Owner,
    events: &mut Queue,
    event: &Event,
    online: bool,
    now: u64,
    timeout: u64,
    invalid_state: i32,
) -> bool {
    if !online {
        if matches!(event.phase, SHOT_START | NORMAL_BREW) {
            coffee_bookoo_timer_skip(Some(owner), Some(event), NOT_READY);
        } else {
            let generation = owner.status.generation;
            coffee_bookoo_timer_end(Some(owner), Some(event), now, timeout);
            coffee_bookoo_timer_connection_lost(Some(owner), generation, invalid_state);
        }
        return false;
    }
    // A real machine-end edge must survive a full start/event backlog.
    if coffee_bookoo_timer_event_queue_push(Some(events), Some(event))
        || (event.phase == END && coffee_bookoo_timer_end(Some(owner), Some(event), now, timeout))
    {
        return true;
    }
    const QUEUE_FULL: u8 = 3;
    coffee_bookoo_timer_skip(Some(owner), Some(event), QUEUE_FULL);
    false
}

fn drain(owner: &mut Owner, events: &mut Queue, link: &Link, now: u64, timeout: u64) -> bool {
    // At most eight events while the producer is excluded. On an accepted
    // shot start let the manager attempt tare, then resume draining.
    while let Some(event) = events.pop() {
        match event.phase {
            SHOT_START if link.ready => {
                if coffee_bookoo_timer_begin(
                    Some(owner),
                    Some(&event),
                    link.ready_us,
                    link.generation,
                    link.kind,
                    Some(&link.address),
                    now,
                    timeout,
                ) {
                    if event.flags & START_READY != 0 {
                        coffee_bookoo_timer_start(Some(owner), Some(&event));
                    }
                    return true;
                }
            }
            SHOT_START => coffee_bookoo_timer_skip(Some(owner), Some(&event), NOT_READY),
            NORMAL_BREW => {
                coffee_bookoo_timer_start(Some(owner), Some(&event));
            }
            END => {
                coffee_bookoo_timer_end(Some(owner), Some(&event), now, timeout);
            }
            _ => {}
        }
    }
    false
}

fn prepare(
    owner: &mut Owner,
    link: &Link,
    busy: bool,
    now: u64,
    timeout: u64,
    invalid_state: i32,
    payload: &mut [u8; 6],
) -> u8 {
    if owner.deadline != 0 && now >= owner.deadline {
        return 0;
    }
    let command = owner.next();
    if command == 0 {
        return 0;
    }
    if !link.ready
        || !coffee_bookoo_timer_link_matches(
            Some(owner),
            link.generation,
            link.kind,
            Some(&link.address),
        )
    {
        let generation = owner.status.generation;
        coffee_bookoo_timer_connection_lost(Some(owner), generation, invalid_state);
        return 0;
    }
    let Some(bytes) = payload_for(command) else {
        return 0;
    };
    if busy || !coffee_bookoo_timer_mark_submitted(Some(owner), command, now, timeout) {
        return 0;
    }
    *payload = bytes;
    command
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn service(
    owner: &super::lifecycle::Owner,
    timer: &mut Owner,
    queue: &mut Queue,
    tare: &mut super::tare::Tare,
    turn: &mut crate::snapshots::RadioTurn,
    write: bool,
    mut send: impl FnMut(u32, u32) -> bool,
) -> u8 {
    let link = owner.timer_link();
    let radio = owner.link_view();
    let probing = owner.probe.busy() || owner.readback.pending();
    let now = turn.now_us;
    let timeout = turn.config.timeout_us;
    // Keep drain and prepare in one critical section. A published
    // end can still cancel a start that has not been submitted.
    while drain(timer, queue, &link, now, timeout) {
        if !probing {
            tare.enqueue(
                &crate::snapshots::TareInput {
                    automatic: 1,
                    now_us: now,
                    generation: link.generation,
                    sequence: radio.sequence,
                    address_type: link.kind,
                    address: link.address,
                    ..crate::snapshots::TareInput::EMPTY
                },
                &mut send,
            );
        }
    }
    if !write {
        return 0;
    }

    let command = prepare(
        timer,
        &link,
        probing || tare.busy(),
        now,
        timeout,
        turn.config.invalid_state,
        &mut turn.payload,
    );
    if command != 0 {
        turn.link.value = radio.command;
        turn.link.connection = radio.handle;
        turn.link.generation = link.generation;
    }
    command
}

pub(super) fn receipt(
    owner: &mut Owner,
    generation: u32,
    kind: u8,
    address: Option<&[u8; 6]>,
    submitted: u8,
    result: i32,
    now: u64,
) -> bool {
    if submitted != 0 {
        // An immediate NimBLE rejection is a definite write failure, even
        // for negative codes. Preserve the signed diagnostic for the UI.
        if owner.status.generation != generation
            || owner.inflight != submitted
            || !coffee_bookoo_timer_complete(Some(owner), submitted, 1, now)
        {
            return false;
        }
        owner.status.transport = result;
        return true;
    }
    let pending = owner.inflight;
    coffee_bookoo_timer_link_matches(Some(owner), generation, kind, address)
        && coffee_bookoo_timer_complete(Some(owner), pending, result, now)
}

fn snapshot(owner: &Owner, queue: &Queue, out: &mut MaybeUninit<Status>) -> u32 {
    out.write(owner.status);
    queue.dropped
}
#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_state_name(state: u8) -> *const c_char {
    match state {
        QUEUED => c"queued",
        SUBMITTED => c"submitted",
        RUNNING => c"running_unconfirmed",
        STOP_QUEUED => c"stop_queued",
        STOP_SUBMITTED => c"stop_submitted",
        COMPLETE => c"complete",
        SKIPPED => c"skipped",
        ERROR => c"error",
        UNKNOWN => c"unknown",
        WAITING => c"waiting_for_start",
        _ => c"none",
    }
    .as_ptr()
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_command_state_name(state: u8) -> *const c_char {
    match state {
        QUEUED => c"queued",
        SUBMITTED => c"submitted",
        WRITTEN => c"transport_complete",
        WRITE_ERROR => c"error",
        WRITE_UNKNOWN => c"unknown",
        _ => c"not_requested",
    }
    .as_ptr()
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_command_name(cmd: u8) -> *const c_char {
    match cmd {
        RESET => c"reset",
        START => c"start",
        STOP => c"stop",
        _ => c"none",
    }
    .as_ptr()
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_bookoo_timer_reason_name(reason: u8) -> *const c_char {
    match reason {
        NOT_READY => c"owner_not_ready",
        LATE => c"late_connection",
        3 => c"event_queue_full",
        INVALID => c"invalid_event",
        ENDED_EARLY => c"ended_before_start",
        TRANSPORT_ERROR => c"transport_error",
        DISCONNECT => c"disconnect",
        TIMEOUT => c"write_timeout",
        9 => c"connection_changed",
        _ => c"none",
    }
    .as_ptr()
}
