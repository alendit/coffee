//! Startup, reconnect backoff, and verification of a tare after write completion.
#[cfg(not(target_arch = "xtensa"))]
use crate::Context;
use core::mem::MaybeUninit;

const DISABLED: u32 = 0;
const QUEUED: u32 = 1;
const STARTING: u32 = 2;
const HOST_SYNC: u32 = 3;
const SCANNING: u32 = 4;
const SELECTABLE: u32 = 5;
const CONNECTING: u32 = 6;
const DISCOVERING: u32 = 7;
const SUBSCRIBING: u32 = 8;
const READY: u32 = 9;
const RECONNECTING: u32 = 10;
const FAILED: u32 = 11;

const MANAGER_TASK: u32 = 1;
const NIMBLE_INIT: u32 = 2;
const HOST_TASK: u32 = 3;
const SYNC_STAGE: u32 = 4;
const SCAN_STAGE: u32 = 5;

#[repr(C)]
pub struct Lifecycle {
    state: u32,
    stage: u32,
    error: i32,
    requested: bool,
    attempts: u8,
}

#[cfg(not(target_arch = "xtensa"))]
callback!(start, Start, () -> i32);
#[cfg(not(target_arch = "xtensa"))]
#[repr(C)]
pub struct Ops {
    ctx: Context,
    init: Option<Start>,
    host: Option<Start>,
}

impl Lifecycle {
    fn fail(&mut self, stage: u32, error: i32) {
        if self.state != FAILED {
            self.state = FAILED;
            self.stage = stage;
            self.error = error;
        }
    }

    fn result(&mut self, stage: u32, result: i32, next: u32, next_stage: u32) -> bool {
        if self.state != STARTING || self.stage != stage {
            return false;
        }
        if result != 0 {
            self.fail(stage, result);
            return false;
        }
        self.state = next;
        self.stage = next_stage;
        true
    }

    fn transition(&mut self, next: u32, stage: u32) -> bool {
        match (self.state, next) {
            (SCANNING, SELECTABLE | CONNECTING | RECONNECTING | FAILED)
            | (SELECTABLE, SCANNING | CONNECTING | FAILED)
            | (CONNECTING, DISCOVERING | RECONNECTING | FAILED)
            | (DISCOVERING, SUBSCRIBING | RECONNECTING | FAILED)
            | (SUBSCRIBING, READY | RECONNECTING | FAILED)
            | (READY, CONNECTING | RECONNECTING)
            | (RECONNECTING, SCANNING | CONNECTING | SELECTABLE | FAILED) => (),
            _ => {
                self.fail(stage, -1);
                return false;
            }
        }
        if matches!(
            (self.state, next),
            (READY, RECONNECTING) | (SELECTABLE, CONNECTING) | (_, READY)
        ) {
            self.attempts = 0;
        }
        self.state = next;
        self.stage = stage;
        true
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_init(out: Option<&mut MaybeUninit<Lifecycle>>) {
    if let Some(out) = out {
        unsafe { out.as_mut_ptr().write_bytes(0, 1) }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_take_connection_attempt(
    pending: Option<&mut u32>,
    generation: u32,
) -> bool {
    let Some(pending) = pending else { return false };
    if generation == 0 || *pending != generation {
        return false;
    }
    *pending = 0;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_request_start(owner: Option<&mut Lifecycle>) -> bool {
    let Some(owner) = owner else { return false };
    if owner.state != DISABLED || owner.requested {
        return false;
    }
    owner.requested = true;
    owner.state = QUEUED;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_fail(
    owner: Option<&mut Lifecycle>,
    stage: u32,
    error: i32,
) {
    if let Some(o) = owner {
        o.fail(stage, error)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_begin_activation(owner: Option<&mut Lifecycle>) -> bool {
    let Some(o) = owner else { return false };
    if !o.requested || o.state != QUEUED {
        return false;
    }
    o.state = STARTING;
    o.stage = NIMBLE_INIT;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_nimble_init_result(
    owner: Option<&mut Lifecycle>,
    status: i32,
) -> bool {
    owner.is_some_and(|o| o.result(NIMBLE_INIT, status, STARTING, HOST_TASK))
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_host_task_result(
    owner: Option<&mut Lifecycle>,
    status: i32,
) -> bool {
    owner.is_some_and(|o| o.result(HOST_TASK, status, HOST_SYNC, SYNC_STAGE))
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_scale_lifecycle_activate(
    owner: *mut Lifecycle,
    ops: Option<&Ops>,
) -> bool {
    let Some(ops) = ops else { return false };
    let (Some(init), Some(host)) = (ops.init, ops.host) else {
        return false;
    };
    // Release the mutable borrow during each host callback.
    if !coffee_scale_lifecycle_begin_activation(unsafe { owner.as_mut() }) {
        return false;
    }
    let result = start(init, ops.ctx);
    if !coffee_scale_lifecycle_nimble_init_result(unsafe { owner.as_mut() }, result) {
        return false;
    }
    let result = start(host, ops.ctx);
    coffee_scale_lifecycle_host_task_result(unsafe { owner.as_mut() }, result)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_on_sync(owner: Option<&mut Lifecycle>) -> bool {
    let Some(o) = owner else { return false };
    if o.state != HOST_SYNC {
        return false;
    }
    o.state = SCANNING;
    o.stage = SCAN_STAGE;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_expire_startup(
    owner: Option<&mut Lifecycle>,
    error: i32,
) -> bool {
    let Some(o) = owner else { return false };
    if !matches!(o.state, QUEUED | STARTING | HOST_SYNC) {
        return false;
    }
    o.fail(if o.stage == 0 { MANAGER_TASK } else { o.stage }, error);
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_transition(
    owner: Option<&mut Lifecycle>,
    next: u32,
    stage: u32,
) -> bool {
    owner.is_some_and(|o| o.transition(next, stage))
}

fn reconnect_failed(owner: Option<&mut Lifecycle>) -> bool {
    let Some(o) = owner else { return false };
    if o.state != RECONNECTING {
        return false;
    }
    if o.attempts < 3 {
        o.attempts += 1
    }
    true
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_lifecycle_reconnect_delay_ms(owner: Option<&Lifecycle>) -> u32 {
    match owner.map_or(0, |o| o.attempts) {
        0 | 1 => 500,
        2 => 1500,
        _ => 30000,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_lifecycle_schedule_reconnect_retry_us(
    mut owner: Option<&mut Lifecycle>,
    now: u64,
) -> u64 {
    if !reconnect_failed(owner.as_deref_mut()) {
        return 0;
    }
    let delay = coffee_scale_lifecycle_reconnect_delay_ms(owner.as_deref());
    now.wrapping_add(u64::from(delay) * 1000)
}

const TRANSPORT_COMPLETE: u32 = 3;
const VERIFIED: u32 = 4;
const UNKNOWN: u32 = 5;

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_tare_request_allowed(state: u32, id: u32, ack: u32) -> bool {
    match state {
        0 => id == 0 && ack == 0,
        VERIFIED | UNKNOWN => id != 0 && id == ack,
        _ => false,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_tare_verify_candidate(
    state: u32,
    generation: u32,
    seq: u32,
    received: u64,
    weight: i32,
    tare_generation: u32,
    tare_seq: u32,
    completed: u64,
) -> bool {
    state == TRANSPORT_COMPLETE
        && generation == tare_generation
        && seq > tare_seq
        && received > completed
        && weight == 0
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_tare_disposition_unknown_on_disconnect(state: u32) -> bool {
    matches!(state, 1..=TRANSPORT_COMPLETE)
}

const _: () = assert!(size_of::<Lifecycle>() == 16);
