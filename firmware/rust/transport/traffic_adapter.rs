//! Snapshot values cross the binding. The worker borrows the live
//! counters only while its platform holds the UART state lock.
use crate::snapshots::UartTraffic;
use core::{cell::UnsafeCell, mem::MaybeUninit};
struct Shared(UnsafeCell<UartTraffic>);
// SAFETY: supervisor reset, both directions, and the binding all use
// the same lock. No borrowed data crosses a lock release.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(UartTraffic::EMPTY));

pub(super) unsafe fn locked(apply: impl FnOnce(&mut UartTraffic)) {
    apply(unsafe { &mut *STATE.0.get() });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_uart_traffic_reset_locked() {
    unsafe { locked(UartTraffic::reset) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_uart_traffic_snapshot_locked(out: &mut MaybeUninit<UartTraffic>) {
    unsafe { locked(|state| state.snapshot(out)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_uart_traffic_event_locked(kind: u8, port: u32, value: u32) {
    unsafe { locked(|state| state.observe(kind, port as usize, value)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_rx_to_tx_histogram_record(
    histogram: &mut crate::snapshots::Latency,
    start: u64,
    end: u64,
    complete: bool,
) {
    histogram.record(start, end, complete);
}
