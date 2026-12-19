//! The UART state lock protects the command ledger. Every result is detached
//! before the driver can release that lock to submit to a queue.
use super::receipts::{Commands, Drain};
use crate::snapshots::CommandReceipt;
use core::{cell::UnsafeCell, mem::MaybeUninit};

use super::command::*;

struct Shared(UnsafeCell<Commands>);
// SAFETY: the two workers and all producers hold the same UART state lock.
// No method calls out or lends state back to the caller.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(Commands::EMPTY));

pub(crate) unsafe fn locked<T>(op: impl FnOnce(&mut Commands) -> T) -> T {
    op(unsafe { &mut *STATE.0.get() })
}

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_uart_lock_state(enter: bool);
}

/// The caller holds control_lock. Read the core in PSRAM before entering
/// the UART spinlock so only two internal RAM bytes change under that lock.
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_control_publish_routes(
    core: &crate::control::Core,
    #[cfg(not(target_arch = "xtensa"))] lock: extern "C" fn(bool),
) {
    let routes = core.routes();
    #[cfg(target_arch = "xtensa")]
    let lock = |enter| unsafe { coffee_uart_lock_state(enter) };
    lock(true);
    unsafe { locked(|state| state.publish(routes)) }
    lock(false);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_control_owned_mask() -> u8 {
    unsafe { locked(|state| state.owned()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_claim(mask: u8, acquire: bool) -> bool {
    unsafe { locked(|state| state.claim(mask, acquire)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_commands_settled(mask: u8) -> bool {
    unsafe { locked(|state| state.settled(mask)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_pending(port: u8) -> u8 {
    unsafe { locked(|state| state.pending(usize::from(port))) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_drain(port: u8) -> u8 {
    match unsafe { locked(|state| state.drain(usize::from(port))) } {
        Drain::Wait => WAIT,
        Drain::Cancel => CANCEL,
        Drain::Done => DONE,
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_begin(
    port: u8,
    length: u8,
    now: u64,
    worker: bool,
    cleanup: bool,
    id: &mut u32,
    out: &mut MaybeUninit<CommandReceipt>,
) -> u8 {
    let request = super::receipts::Request {
        port,
        length,
        now,
        worker,
        cleanup,
    };
    use super::receipts::Dispatch;
    *id = 0;
    match unsafe { locked(|state| state.begin(request)) } {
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
unsafe extern "C" fn coffee_command_take(port: u8, id: u32) -> bool {
    unsafe { locked(|state| state.take(usize::from(port), id)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_cancel(port: u8, id: u32) {
    unsafe { locked(|state| state.cancel(usize::from(port), id)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_submitted(
    id: u32,
    sent: bool,
    out: &mut MaybeUninit<CommandReceipt>,
) {
    unsafe { locked(|state| state.submitted(id, sent, out.write(CommandReceipt::EMPTY))) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_finish(
    port: u8,
    id: u32,
    result: u8,
    enqueued: u16,
    at: u64,
) -> u8 {
    unsafe { locked(|state| state.finish(usize::from(port), id, u32::from(result), enqueued, at)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_read(id: u32, out: &mut MaybeUninit<CommandReceipt>) {
    unsafe { locked(|state| state.read(id, out.write(CommandReceipt::EMPTY))) }
}
