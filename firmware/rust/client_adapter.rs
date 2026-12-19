//! One UART service survives every VM. All access to its client occurs
//! inside the UART state lock. No identity borrow survives a driver call.
use crate::client::{Id, Session, session_id, workspace::Client};
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct Shared(UnsafeCell<Client>);
// SAFETY: the binding holds the UART state lock, including for reads.
// The only way out of a borrow is a detached copy or a scalar result.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(Client::EMPTY));

unsafe fn locked<T>(op: impl FnOnce(&mut Client) -> T) -> T {
    op(unsafe { &mut *STATE.0.get() })
}

pub(super) mod workspace;

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_client_present() -> bool {
    unsafe { locked(|client| client.present()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_client_retry(
    booted: bool,
    state: u32,
    profile: &Id,
    id: &Id,
    expected: &Id,
) -> bool {
    unsafe { locked(|client| client.retry(booted, state, profile, id, expected)) }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_session_id_valid(session: &Session) -> bool {
    session_id(session).is_some()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_client_may_open(
    session: &Session,
    profile: &Id,
    id: &Id,
    expected: &Id,
) -> bool {
    unsafe { locked(|client| client.may_open(session, profile, id, expected)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_client_opened(session: &Session) {
    unsafe { locked(|client| client.opened(session)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_client_running(
    lifecycle: u8,
    committed: bool,
    stopping: bool,
    fault: u8,
) -> bool {
    unsafe { locked(|client| client.running(lifecycle, committed, stopping, fault)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_client_snapshot(out: &mut MaybeUninit<Id>) {
    out.write(unsafe { locked(|client| client.snapshot()) });
}
