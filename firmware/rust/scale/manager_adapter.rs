//! Platform entry point, exclusive task storage and synchronous radio calls.
use super::gatt::Ops;
use super::manager::{self, Batch};
use super::{CAPACITY, Event, RawFrame};
use crate::snapshots::RadioTurn;
use core::{
    cell::UnsafeCell,
    sync::atomic::{AtomicBool, Ordering},
};

// The device uses separate linked adapters. Only the recurring path
// may borrow a batch or a scale event.
#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    safe fn coffee_slot_clock() -> u64;
    fn coffee_scale_startup(op: u8, turn: &mut RadioTurn) -> i32;
    fn coffee_scale_service(
        op: u8,
        turn: &mut RadioTurn,
        batch: Option<&mut Batch>,
        event: Option<&Event>,
    ) -> i32;
}

#[cfg(not(target_arch = "xtensa"))]
type Service = extern "C" fn(u8, &mut RadioTurn, Option<&mut Batch>, Option<&Event>) -> i32;

#[repr(C)]
pub(super) struct Driver {
    #[cfg(not(target_arch = "xtensa"))]
    pub startup: extern "C" fn(u8, &mut RadioTurn) -> i32,
    #[cfg(not(target_arch = "xtensa"))]
    pub service: Service,
    pub(super) gatt: Ops,
}

#[cfg(target_arch = "xtensa")]
pub(super) fn clock_us() -> u64 {
    coffee_slot_clock()
}

impl Driver {
    #[inline(always)]
    pub(super) fn startup(&self, op: u8, turn: &mut RadioTurn) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.startup)(op, turn)
        }
        #[cfg(target_arch = "xtensa")]
        // SAFETY: initialization returns before this turn is reused.
        unsafe {
            coffee_scale_startup(op, turn)
        }
    }
    #[inline(always)]
    pub(super) fn service(
        &self,
        op: u8,
        turn: &mut RadioTurn,
        batch: Option<&mut Batch>,
        event: Option<&Event>,
    ) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.service)(op, turn, batch, event)
        }
        #[cfg(target_arch = "xtensa")]
        // SAFETY: the owner lends these disjoint buffers for a single
        // synchronous operation. The adapter copies any queued value.
        unsafe {
            coffee_scale_service(op, turn, batch, event)
        }
    }
}

// Only the single manager may borrow these buffers. Keeping the driver
// turn beside the batch avoids retaining a large frame through discovery,
// publication and notification. The producer uses a separate handoff ring.
struct Buffers {
    turn: RadioTurn,
    batch: Batch,
    processor: core::mem::MaybeUninit<super::Processor>,
}
struct Slot(UnsafeCell<Buffers>);
// SAFETY: ACTIVE guards the only access for the entire manager lifetime.
unsafe impl Sync for Slot {}
static ACTIVE: AtomicBool = AtomicBool::new(false);
static SLOT: Slot = Slot(UnsafeCell::new(Buffers {
    turn: RadioTurn::EMPTY,
    batch: [RawFrame::EMPTY; CAPACITY],
    processor: core::mem::MaybeUninit::uninit(),
}));

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_task(driver: &Driver) {
    if ACTIVE.swap(true, Ordering::Acquire) {
        return;
    }
    // SAFETY: this task exclusively acquired the slot above.
    let Buffers {
        turn,
        batch,
        processor,
    } = unsafe { &mut *SLOT.0.get() };
    // Only the host can start the same manager again within one boot.
    #[cfg(not(target_arch = "xtensa"))]
    {
        *turn = RadioTurn::EMPTY;
    }
    // Retain the filter history beside the detached batch, without
    // carrying it on the radio stack through callbacks and publication.
    manager::run(
        driver,
        turn,
        batch,
        processor.write(super::Processor::default()),
    );
    #[cfg(not(target_arch = "xtensa"))]
    ACTIVE.store(false, Ordering::Release);
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_scale_host_tare(driver: &Driver, turn: &mut RadioTurn, loss: i32) {
    manager::host_tare(driver, turn, loss)
}
