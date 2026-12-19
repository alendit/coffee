//! Synchronous IDF operations and a short, exclusive loan of the command
//! ledger. The host supplies the same lock contract as the board.
use super::{receipts::Commands, with_commands_locked};
use crate::snapshots::UartTransfer;
include!(concat!(env!("OUT_DIR"), "/worker_commands.rs"));

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_uart_worker_io(direction: u32, op: u8, buffer: &mut UartTransfer) -> i32;
}
#[cfg(not(target_arch = "xtensa"))]
type Service = extern "C" fn(u32, u8, &mut UartTransfer) -> i32;

pub(super) struct Endpoint {
    direction: u32,
    #[cfg(not(target_arch = "xtensa"))]
    service: Service,
}

impl Endpoint {
    #[inline(always)]
    pub(super) fn io(&self, op: u8, transfer: &mut UartTransfer) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.service)(self.direction, op, transfer)
        }
        #[cfg(target_arch = "xtensa")]
        // The adapter uses only this direction's queues and consumes the
        // buffer synchronously. A received item never crosses a release.
        unsafe {
            coffee_uart_worker_io(self.direction, op, transfer)
        }
    }

    pub(super) fn port(&self) -> usize {
        self.direction as usize
    }

    pub(super) fn locked<T>(
        &self,
        transfer: &mut UartTransfer,
        op: impl FnOnce(&mut Commands, &UartTransfer) -> T,
    ) -> T {
        self.io(ENTER, transfer);
        // SAFETY: ENTER acquires the UART state lock used by both workers
        // and the client. The closure returns only detached results.
        let result = unsafe { with_commands_locked(|state| op(state, transfer)) };
        self.io(LEAVE, transfer);
        result
    }
}

#[cfg(target_arch = "xtensa")]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_uart_worker_task(direction: *mut core::ffi::c_void) {
    // IDF passes an integer task argument, never a pointer into the
    // supervisor's stack or a borrowed session descriptor.
    Endpoint {
        direction: direction.addr() as u32,
    }
    .work();
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_test_uart_worker(direction: u32, service: Service) {
    Endpoint { direction, service }.work();
}
