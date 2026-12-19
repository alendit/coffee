//! The platform identity lock fences copies and publication. It is never
//! held during execution, FreeRTOS waits or UART calls.
use super::mail;
use super::{Command, Revocation, Status, mail::Mailbox};
use core::{
    cell::UnsafeCell,
    ffi::{CStr, c_char},
    mem::MaybeUninit,
    sync::atomic::{
        AtomicU32,
        Ordering::{Acquire, Release},
    },
};

unsafe extern "C" {
    #[link_name = "coffee_brew_launch_io"]
    pub(super) safe fn launch(op: u8) -> bool;
    #[link_name = "coffee_brew_has_task"]
    pub(super) safe fn has_task() -> bool;
    #[link_name = "coffee_brew_try_lock"]
    pub(super) safe fn try_lock(timeout: u32) -> bool;
    #[link_name = "coffee_brew_unlock"]
    pub(super) safe fn unlock();
    #[link_name = "coffee_brew_pause"]
    pub(super) safe fn pause();
    safe fn coffee_mail_enter();
    safe fn coffee_mail_leave();
}

// Keep the lock primitives shared between the task and management paths.
#[inline(never)]
fn enter() {
    coffee_mail_enter()
}
#[inline(never)]
fn leave() {
    coffee_mail_leave()
}

struct Shared {
    state: UnsafeCell<Mailbox>,
    slot: UnsafeCell<Command>,
}

// All state accesses are serialized by the identity lock. The only unlocked
// reference is the worker's immutable Pending. While it exists, a non-idle slot forbids
// a producer write, even if the submitting client is no longer waiting.
unsafe impl Sync for Shared {}
static SHARED: Shared = Shared {
    state: UnsafeCell::new(Mailbox::NEW),
    slot: UnsafeCell::new(Command::EMPTY),
};
const IDLE: u32 = 0;
const QUEUED: u32 = 1;
const RUNNING: u32 = 2;
static SLOT: AtomicU32 = AtomicU32::new(IDLE);
fn busy() -> bool {
    SLOT.load(Acquire) != IDLE
}
static EPOCH: AtomicU32 = AtomicU32::new(0);

fn locked<R>(f: impl FnOnce(&mut Mailbox) -> R) -> R {
    enter();
    let result = f(unsafe { &mut *SHARED.state.get() });
    leave();
    result
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_brew_runtime_start(create_failed: &mut MaybeUninit<bool>) -> bool {
    mail::start(create_failed.write(false))
}

#[unsafe(no_mangle)]
extern "C" fn coffee_brew_runtime_command(
    input: Option<&Command>,
    timeout: u32,
    status: Option<&mut MaybeUninit<Status>>,
) -> mail::ResultCode {
    match input {
        Some(command) => mail::command(command, timeout, status),
        None => mail::ResultCode::Unavailable,
    }
}

#[inline(never)]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_brew_runtime_revoke(
    id: *const c_char,
    reason: *const c_char,
    source: *const c_char,
) {
    // SAFETY: all non-null arguments are NUL-terminated for this call.
    // The Rust owner copies them before any cancellation is published.
    let bytes = |p: *const c_char| (!p.is_null()).then(|| unsafe { CStr::from_ptr(p) }.to_bytes());
    if let Some(session) = bytes(id) {
        mail::revoke(session, bytes(reason), bytes(source));
    }
}

pub(super) fn advance(ok: bool) -> u8 {
    locked(|state| {
        let op = state.launch(ok);
        EPOCH.store(state.epoch, Release);
        op
    })
}

pub(super) fn submit(input: &Command) -> u32 {
    locked(|state| {
        if busy() {
            return 0;
        }
        let id = state.submit(unsafe { &mut *SHARED.slot.get() }, input);
        if id != 0 {
            SLOT.store(QUEUED, Release);
        }
        id
    })
}

pub(super) fn receipt(id: u32) -> i32 {
    if busy() {
        return 0;
    }
    locked(|state| state.receipt(id))
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn coffee_brew_runtime_status(out: Option<&mut MaybeUninit<Status>>) {
    if let Some(out) = out {
        locked(|state| {
            out.write(state.status).management_busy = busy() as u8;
        });
    }
}
#[unsafe(no_mangle)]
extern "C" fn coffee_brew_runtime_revocation(out: Option<&mut MaybeUninit<Revocation>>) {
    if let Some(out) = out {
        locked(|state| {
            out.write(state.revoked);
        });
    }
}

pub(super) fn cancel(record: &Revocation) -> bool {
    let cancelled = locked(|state| {
        let pending = busy().then(|| unsafe { &*SHARED.slot.get() });
        if !state.revoke(record, pending) {
            return false;
        }
        EPOCH.store(state.epoch, Release);
        true
    });
    if cancelled {
        super::io::output_release(&record.session_id);
        super::io::button_release(&record.session_id);
        super::io::release(&record.session_id, super::OWNER_ID);
    }
    cancelled
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn coffee_brew_runtime_epoch() -> u32 {
    EPOCH.load(Acquire)
}
pub(super) fn arm(cmd: &Command) -> bool {
    locked(|state| state.arm(cmd))
}
pub(super) fn disarm() {
    locked(Mailbox::disarm)
}
pub(super) fn publish(status: &Status) {
    locked(|state| state.publish(status, false))
}

// Only the permanent worker can acquire this token. Consuming it publishes
// completion and allows the next producer to replace the slot.
pub(super) struct Pending(());
impl core::ops::Deref for Pending {
    type Target = Command;
    fn deref(&self) -> &Command {
        unsafe { &*SHARED.slot.get() }
    }
}
impl Pending {
    pub(super) fn complete(self, status: &Status) {
        locked(|state| {
            state.publish(status, true);
            SLOT.store(IDLE, Release);
        });
    }
}
pub(super) fn take_command() -> Option<Pending> {
    if SLOT.load(Acquire) != QUEUED {
        return None;
    }
    SLOT.compare_exchange(QUEUED, RUNNING, Acquire, Acquire)
        .ok()
        .map(|_| Pending(()))
}

#[cfg(feature = "brew-host")]
pub(super) unsafe fn reset() {
    // The host fixture only resets between complete, serialized turns.
    locked(|state| {
        state.ready_for_test();
        SLOT.store(IDLE, Release);
        EPOCH.store(state.epoch, Release);
    })
}
