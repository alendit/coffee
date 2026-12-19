//! The UART state lock protects each call. Every result is detached
//! before the driver can release that lock to submit to a queue.
use super::{Admission, receipts::Commands};
use crate::snapshots::CommandReceipt;
use core::{cell::UnsafeCell, mem::MaybeUninit};

include!(concat!(env!("OUT_DIR"), "/command_admission.rs"));

struct Shared(UnsafeCell<Commands>);
// SAFETY: the two workers and all producers hold the same UART state lock.
// No method calls out or lends state back to the caller.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(Commands::EMPTY));

unsafe fn locked<T>(op: impl FnOnce(&mut Commands) -> T) -> T {
    op(unsafe { &mut *STATE.0.get() })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_claim(mask: u8, acquire: bool) -> bool {
    unsafe { locked(|state| state.claim(mask, acquire)) }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_commands_settled(admission: &Admission, inflight: u8, mask: u8) -> bool {
    admission.settled(inflight, mask)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_begin(
    admission: &mut Admission,
    port: u8,
    length: u8,
    now: u64,
    worker: bool,
    owned: u8,
    cleanup: bool,
    limit: u8,
    id: &mut u32,
    out: &mut MaybeUninit<CommandReceipt>,
) -> u8 {
    let request = super::receipts::Request {
        port,
        length,
        now,
        worker,
        owned,
        cleanup,
        limit,
    };
    use super::receipts::Dispatch;
    *id = 0;
    match unsafe { locked(|state| state.begin(admission, request)) } {
        Dispatch::Unavailable => return NO_WORKER,
        Dispatch::Owned => return OWNED,
        Dispatch::Full => return NO_RECEIPT,
        Dispatch::Busy(receipt) => {
            out.write(receipt);
        }
        Dispatch::Send(ticket) => *id = ticket,
    }
    ACCEPTED
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_issue(direction: u8, length: u8, now: u64) -> u32 {
    unsafe { locked(|state| state.receipts.issue(direction, length, now)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_submitted(
    id: u32,
    sent: bool,
    out: &mut MaybeUninit<CommandReceipt>,
) {
    unsafe {
        locked(|state| {
            state
                .receipts
                .submitted(id, sent, out.write(CommandReceipt::EMPTY))
        })
    }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_finish(id: u32, result: u8, enqueued: u16, at: u64) -> u8 {
    unsafe { locked(|state| state.receipts.finish(id, result, enqueued, at)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_read(id: u32, out: &mut MaybeUninit<CommandReceipt>) {
    unsafe { locked(|state| state.receipts.read(id, out.write(CommandReceipt::EMPTY))) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_commands_clear() {
    unsafe { locked(|state| state.receipts.clear()) }
}
