//! Synchronous IDF operations and a short, exclusive loan of the command
//! ledger. The host supplies the same lock contract as the board.
use super::{receipts::Commands, with_commands_locked};
use crate::control::{Core, Event, RequestLedger};
use crate::snapshots::UartTransfer;
use core::ptr::null_mut;
use core::{
    cell::UnsafeCell,
    mem::MaybeUninit,
    sync::atomic::{AtomicBool, Ordering},
};

pub(super) struct Scratch {
    pub(super) event: MaybeUninit<Event>,
    pub(super) raw: [u8; 64],
}

struct Slot {
    active: AtomicBool,
    buffers: UnsafeCell<(UartTransfer, Scratch)>,
}

// SAFETY: run_worker acquires the direction once at task entry. Neither
// buffer escapes the synchronous call and re-entry cannot take the slot.
unsafe impl Sync for Slot {}

static SLOTS: [Slot; 2] = [const {
    Slot {
        active: AtomicBool::new(false),
        buffers: UnsafeCell::new((
            UartTransfer::EMPTY,
            Scratch {
                event: MaybeUninit::uninit(),
                raw: [0; 64],
            },
        )),
    }
}; 2];

fn run_worker(mut endpoint: Endpoint) {
    let Some(slot) = SLOTS.get(endpoint.port()) else {
        return;
    };
    if slot.active.swap(true, Ordering::Acquire) {
        return;
    }
    // SAFETY: the acquire above excludes every other worker of this
    // direction, including callbacks that try to start it recursively.
    let (transfer, scratch) = unsafe { &mut *slot.buffers.get() };
    endpoint.work(transfer, scratch);
    slot.active.store(false, Ordering::Release);
}

#[repr(C)]
struct Access {
    time_us: u64,
    // The control core is opaque to C. Only the borrower below may
    // interpret its Rust layout, while holding the control lock.
    core: *mut core::ffi::c_void,
    ledger: *mut RequestLedger,
}

impl Access {
    const EMPTY: Self = Self {
        time_us: 0,
        core: null_mut(),
        ledger: null_mut(),
    };
}
include!(concat!(env!("OUT_DIR"), "/worker_commands.rs"));

#[derive(Default)]
#[repr(C)]
pub(super) struct Metrics {
    pub(super) rx_us: u64,
    pub(super) end_us: u64,
    pub(super) wait_us: u64,
    bytes: *const u8,
    pub(super) length: usize,
    pub(super) count: usize,
    pub(super) target: u32,
    pub(super) ticks: u32,
    pub(super) origin: u8,
    pub(super) flags: u8,
    pub(super) complete: bool,
    pub(super) measured: bool,
    pub(super) enqueued: bool,
}

impl Metrics {
    pub(super) fn new(target: u32, rx_us: u64, origin: u8, length: usize) -> Self {
        Self {
            target,
            rx_us,
            origin,
            length,
            ..Self::default()
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
type Transmit = extern "C" fn(u32, u8, &Metrics, Option<&Event>) -> i32;

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_uart_tx_io(direction: u32, op: u8, tx: &Metrics, event: Option<&Event>) -> i32;
    fn coffee_uart_frame_io(
        direction: u32,
        op: u8,
        access: &mut Access,
        event: Option<&mut Event>,
    ) -> i32;
    fn coffee_uart_worker_io(direction: u32, op: u8, buffer: &mut UartTransfer) -> i32;
}
#[cfg(not(target_arch = "xtensa"))]
type Service = extern "C" fn(u32, u8, &mut UartTransfer) -> i32;

#[cfg(not(target_arch = "xtensa"))]
type Frame = extern "C" fn(u32, u8, &mut Access, Option<&mut Event>) -> i32;

pub(super) struct Endpoint {
    direction: u32,
    #[cfg(not(target_arch = "xtensa"))]
    service: Service,
    #[cfg(not(target_arch = "xtensa"))]
    control: Frame,
    #[cfg(not(target_arch = "xtensa"))]
    tx: Transmit,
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

    #[inline(always)]
    fn frame_io(&self, op: u8, access: &mut Access, event: Option<&mut Event>) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.control)(self.direction, op, access, event)
        }
        #[cfg(target_arch = "xtensa")]
        unsafe {
            coffee_uart_frame_io(self.direction, op, access, event)
        }
    }

    pub(super) fn borrow<T>(
        &self,
        publish: bool,
        op: impl FnOnce(&mut Core, &mut RequestLedger) -> T,
    ) -> Option<T> {
        let mut access = Access::EMPTY;
        if self.frame_io(BORROW, &mut access, None) == 0 {
            return None;
        }
        // SAFETY: BORROW holds the control lock. Non-null loans are
        // aligned, initialized and disjoint until RETURN. Neither
        // reference can escape the closure or overlap publication.
        let result = unsafe {
            access
                .core
                .cast::<Core>()
                .as_mut()
                .zip(access.ledger.as_mut())
        }
        .map(|(core, ledger)| op(core, ledger));
        if publish && result.is_some() {
            self.frame_io(PUBLISH, &mut access, None);
        }
        self.frame_io(RETURN, &mut access, None);
        result
    }

    // A clock sample needs a second Access while the control loan
    // is live. Keep that temporary off the frame parser's call path.
    #[inline(never)]
    pub(super) fn now(&self) -> u64 {
        let mut access = Access::EMPTY;
        self.frame_io(CLOCK, &mut access, None);
        access.time_us
    }

    #[inline(always)]
    pub(super) fn driver(&self, op: u8, tx: &Metrics, event: Option<&Event>) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.tx)(self.direction, op, tx, event)
        }
        #[cfg(target_arch = "xtensa")]
        // SAFETY: all operations are synchronous. WRITE and RAW only
        // read the slice lent by bytes(), and no pointer is retained.
        unsafe {
            coffee_uart_tx_io(self.direction, op, tx, event)
        }
    }

    pub(super) fn bytes(&self, op: u8, metrics: &mut Metrics, data: &[u8]) -> i32 {
        metrics.bytes = data.as_ptr();
        metrics.length = data.len();
        let result = self.driver(op, metrics, None);
        metrics.bytes = core::ptr::null();
        result
    }

    pub(super) fn claimed(&self, tx: &Metrics) -> bool {
        self.driver(TX_ENTER, tx, None);
        // SAFETY: the TX driver holds the same state lock as ENTER.
        let mask = unsafe { with_commands_locked(|state| state.owned()) };
        self.driver(TX_LEAVE, tx, None);
        mask & (1u8 << self.direction) != 0
    }

    pub(super) fn send(&self, op: u8, event: &mut Event) {
        let mut access = Access::EMPTY;
        self.frame_io(op, &mut access, Some(event));
    }

    pub(super) fn traffic(
        &self,
        tx: &Metrics,
        update: impl FnOnce(&mut crate::snapshots::UartTraffic),
    ) {
        self.driver(TX_ENTER, tx, None);
        // SAFETY: the transmit adapter holds the state lock.
        unsafe { super::traffic_adapter::locked(update) };
        self.driver(TX_LEAVE, tx, None);
    }

    pub(super) fn traffic_frame(&self, update: impl FnOnce(&mut crate::snapshots::UartTraffic)) {
        let mut access = Access::EMPTY;
        self.frame_io(ENTER, &mut access, None);
        // SAFETY: the frame adapter holds the state lock.
        unsafe { super::traffic_adapter::locked(update) };
        self.frame_io(LEAVE, &mut access, None);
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
    run_worker(Endpoint {
        direction: direction.addr() as u32,
    });
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_test_uart_worker(
    direction: u32,
    service: Service,
    control: Frame,
    tx: Transmit,
) {
    run_worker(Endpoint {
        direction,
        service,
        control,
        tx,
    });
}
