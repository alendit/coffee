//! The binding lends its byte span only for a synchronous submission.
//! The queue receives a value copy and no reference to the caller.
use super::{
    command::*,
    receipts::{Commands, Dispatch},
    with_commands_locked,
};
use crate::{
    control::Core,
    snapshots::{CommandReceipt, UartTransfer},
};
use core::{ffi::c_void, mem::MaybeUninit, ptr::null_mut};

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_uart_command_io(
        op: u8,
        transfer: Option<&mut UartTransfer>,
        handle: &mut *mut c_void,
    ) -> u64;
}
#[cfg(not(target_arch = "xtensa"))]
type Driver = extern "C" fn(u8, Option<&mut UartTransfer>, &mut *mut c_void) -> u64;

pub(super) struct Producer {
    #[cfg(not(target_arch = "xtensa"))]
    driver: Driver,
    queue: *mut c_void,
}
impl Producer {
    #[inline(always)]
    fn io(&self, op: u8, item: Option<&mut UartTransfer>, handle: &mut *mut c_void) -> u64 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.driver)(op, item, handle)
        }
        #[cfg(target_arch = "xtensa")]
        // SAFETY: the C adapter copies the queue item synchronously.
        // Control storage is borrowed only until RELEASE below.
        unsafe {
            coffee_uart_command_io(op, item, handle)
        }
    }
    fn signal(&self, op: u8) -> u64 {
        self.io(op, None, &mut null_mut())
    }
    pub(super) fn running(&self) -> bool {
        self.signal(RUNNING) != 0
    }
    pub(super) fn now(&self) -> u64 {
        self.signal(CLOCK)
    }
    pub(super) fn notify(&self) {
        self.signal(NOTIFY);
    }
    pub(super) fn control(&self, op: impl FnOnce(&mut Core, u64) -> bool) -> Option<bool> {
        let mut handle = null_mut();
        if self.io(BORROW, None, &mut handle) == 0 {
            return None;
        }
        let now = self.now();
        // SAFETY: BORROW grants exclusive access to an initialized
        // core. Only a wake decision can outlive that loan.
        let wake = unsafe { handle.cast::<Core>().as_mut() }.map(|core| op(core, now));
        if wake == Some(true) {
            self.signal(PUBLISH);
        }
        self.signal(RELEASE);
        wake
    }
    pub(super) fn reserve(
        &mut self,
        item: &mut UartTransfer,
        begin: impl FnOnce(&mut Commands, u8) -> Dispatch,
    ) -> Dispatch {
        let mut target = null_mut();
        let flags = self.io(SNAPSHOT, Some(item), &mut target) as u8;
        // SAFETY: SNAPSHOT acquires the same UART state lock used by
        // the workers. A reservation pins the queue until finish().
        let decision = unsafe { with_commands_locked(|state| begin(state, flags)) };
        self.signal(UNLOCK);
        if matches!(decision, Dispatch::Send(_)) {
            self.queue = target;
        }
        decision
    }
    pub(super) fn send(&mut self, item: &mut UartTransfer) -> bool {
        let mut target = core::mem::replace(&mut self.queue, null_mut());
        !target.is_null() && self.io(SEND, Some(item), &mut target) != 0
    }
    pub(super) fn finish(&self, finish: impl FnOnce(&mut Commands)) {
        self.signal(LOCK);
        // SAFETY: the state lock is held for this one ledger update.
        unsafe { with_commands_locked(finish) };
        self.signal(UNLOCK);
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_command_submit(
    direction: u32,
    bytes: *const u8,
    len: usize,
    out: &mut MaybeUninit<CommandReceipt>,
    #[cfg(not(target_arch = "xtensa"))] driver: Driver,
) -> u8 {
    if bytes.is_null() || len > 64 {
        return INVALID;
    }
    let Ok(port) = u8::try_from(direction) else {
        return INVALID;
    };
    // SAFETY: the binding provides an immutable byte span of this length.
    // The Rust owner copies it before performing a single driver operation.
    let payload = unsafe { core::slice::from_raw_parts(bytes, len) };
    Producer {
        #[cfg(not(target_arch = "xtensa"))]
        driver,
        queue: null_mut(),
    }
    .submit(port, payload, out)
}
