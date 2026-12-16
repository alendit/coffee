//! The manager is the only consumer of both radio queues and the raw
//! notification ring. No mutex is held while decoding or recording.
mod link;
use super::gatt::{Gatt, Ops};
use super::{CAPACITY, Event, Processor, RawFrame, Snapshot, record};
use crate::recorder::constants::{
    SCALE_QUALITY, SCALE_QUALITY_CALLBACK_LOSS, SCALE_QUALITY_HANDOFF_LOSS,
    SCALE_REASON_CALLBACK_LOSS, SCALE_REASON_HANDOFF_LOSS,
};
use crate::snapshots::RadioTurn;
use core::{
    cell::UnsafeCell,
    sync::atomic::{AtomicBool, Ordering},
};

include!(concat!(env!("OUT_DIR"), "/radio_commands.rs"));

type Batch = [RawFrame; CAPACITY];
// The device uses separate linked adapters. Only the recurring path
// may borrow a batch, a scale event or the most recent snapshot.
#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_scale_startup(op: u8, turn: &mut RadioTurn) -> i32;
    fn coffee_scale_service(
        op: u8,
        turn: &mut RadioTurn,
        batch: Option<&mut Batch>,
        event: Option<&Event>,
        sample: Option<&Snapshot>,
    ) -> i32;
}

#[cfg(not(target_arch = "xtensa"))]
type Service =
    extern "C" fn(u8, &mut RadioTurn, Option<&mut Batch>, Option<&Event>, Option<&Snapshot>) -> i32;

#[repr(C)]
pub struct Driver {
    #[cfg(not(target_arch = "xtensa"))]
    pub startup: extern "C" fn(u8, &mut RadioTurn) -> i32,
    #[cfg(not(target_arch = "xtensa"))]
    pub service: Service,
    gatt: Ops,
}

impl Driver {
    #[inline(always)]
    fn service(
        &self,
        op: u8,
        turn: &mut RadioTurn,
        batch: Option<&mut Batch>,
        event: Option<&Event>,
        sample: Option<&Snapshot>,
    ) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.service)(op, turn, batch, event, sample)
        }
        #[cfg(target_arch = "xtensa")]
        // SAFETY: the owner lends these disjoint buffers for a single
        // synchronous operation. The adapter copies any queued value.
        unsafe {
            coffee_scale_service(op, turn, batch, event, sample)
        }
    }
}

struct Manager<'a> {
    driver: &'a Driver,
    turn: RadioTurn,
    processor: Processor,
    gatt: Gatt,
}

fn wait_ms(now: u64, deadlines: &[u64; 5]) -> u32 {
    let wake = deadlines.iter().copied().min().unwrap_or(u64::MAX);
    if wake == u64::MAX {
        return u32::MAX;
    }
    wake.saturating_sub(now).div_ceil(1000).min(u32::MAX as u64) as u32
}

impl Manager<'_> {
    fn io(&mut self, op: u8) -> i32 {
        self.driver.service(op, &mut self.turn, None, None, None)
    }

    fn startup(&mut self, op: u8) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.driver.startup)(op, &mut self.turn)
        }
        #[cfg(target_arch = "xtensa")]
        // SAFETY: initialization returns before this turn is reused.
        unsafe {
            coffee_scale_startup(op, &mut self.turn)
        }
    }

    fn start(&mut self) -> bool {
        if self.startup(BEGIN) == 0 {
            return false;
        }
        self.turn.result = self.startup(INIT);
        self.startup(FENCE);
        if self.startup(INIT_RESULT) == 0 {
            return false;
        }
        self.startup(FENCE);
        if self.startup(HOST_ALLOWED) == 0 {
            return false;
        }
        self.turn.result = self.startup(HOST_START);
        self.startup(FENCE);
        self.startup(HOST_RESULT) != 0
    }

    fn drain(&mut self, operation: u8, limit: u8) {
        // A producer can refill a queue while it is drained. Give every
        // source one queue capacity per wake, then re-arm if still busy.
        for _ in 0..limit {
            self.turn.dial = 0;
            self.turn.link.kind = 0;
            self.turn.sequence = self.processor.latest.sequence;
            if self.io(operation) == 0 {
                break;
            }
            self.link();
            if self.turn.dial != 0 {
                self.turn.generation = self.processor.new_generation();
                self.io(CONNECT);
            }
        }
    }

    fn record(&mut self, event: &Event) {
        self.driver
            .service(RECORD, &mut self.turn, None, Some(event), None);
    }

    fn report_loss(&mut self, reason: u8, first: u64, last: u64, count: u32) {
        if count == 0 {
            return;
        }
        self.record(&Event {
            kind: SCALE_QUALITY,
            reason,
            quality_flags: if reason == SCALE_REASON_HANDOFF_LOSS {
                SCALE_QUALITY_HANDOFF_LOSS
            } else {
                SCALE_QUALITY_CALLBACK_LOSS
            },
            received_us: first,
            loss_first_us: first,
            loss_last_us: last,
            generation: self.turn.generation,
            scale_sequence: self.processor.latest.sequence,
            address_type: self.turn.address_type,
            address: self.turn.address,
            count,
            ..Event::EMPTY
        });
    }

    fn take_samples(&mut self, batch: &mut Batch) {
        let lost = self.turn.lost;
        let dropped = self.turn.dropped;
        let count = self
            .driver
            .service(DETACH, &mut self.turn, Some(batch), None, None);
        self.report_loss(
            SCALE_REASON_HANDOFF_LOSS,
            self.turn.handoff_first,
            self.turn.handoff_last,
            self.turn.lost.wrapping_sub(lost),
        );
        self.report_loss(
            SCALE_REASON_CALLBACK_LOSS,
            self.turn.callback_first,
            self.turn.callback_last,
            self.turn.dropped.wrapping_sub(dropped),
        );
        for frame in batch.iter().take(count.max(0) as usize) {
            let result = self.processor.process(frame, self.turn.lost);
            if let Some(event) = record(frame, result, Some(&self.processor.latest)) {
                self.record(&event);
            }
        }
        self.processor.latest.lost_frames = self.turn.lost;
        self.driver.service(
            PUBLISH,
            &mut self.turn,
            None,
            None,
            Some(&self.processor.latest),
        );
    }

    fn run(&mut self, batch: &mut Batch) {
        if !self.start() {
            self.startup(PARK);
            return;
        }
        loop {
            self.io(DEADLINES);
            self.turn.deadlines[4] = self.gatt.deadline();
            self.turn.wait_ms = wait_ms(self.turn.now_us, &self.turn.deadlines);
            let wake = self.io(WAIT);
            if wake < 0 {
                break;
            }
            if wake > 0 {
                self.io(OVERRUN);
                continue;
            }
            self.io(TIMER_EVENTS);
            self.io(TIMER_WRITE);
            self.drain(REQUEST, REQUESTS);
            self.io(TIMER_EVENTS);
            self.drain(CALLBACK, CALLBACKS);
            self.io(TIMER_EVENTS);
            self.expire();
            self.take_samples(batch);
            self.io(TIMER_WRITE);
            self.io(REARM);
        }
    }
}

// A complete batch is too large to keep on the manager stack during
// discovery. Only the single consumer may borrow it. The producer uses
// the independent handoff ring and never receives this reference.
struct Slot(UnsafeCell<Batch>);
// SAFETY: ACTIVE guards the only access for the entire manager lifetime.
unsafe impl Sync for Slot {}
static ACTIVE: AtomicBool = AtomicBool::new(false);
static BATCH: Slot = Slot(UnsafeCell::new([RawFrame::EMPTY; CAPACITY]));

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_task(driver: &Driver) {
    if ACTIVE.swap(true, Ordering::Acquire) {
        return;
    }
    let mut manager = Manager {
        driver,
        turn: RadioTurn::EMPTY,
        processor: Processor::default(),
        gatt: Gatt::default(),
    };
    // SAFETY: this task exclusively acquired the batch above.
    manager.run(unsafe { &mut *BATCH.0.get() });
    #[cfg(not(target_arch = "xtensa"))]
    ACTIVE.store(false, Ordering::Release);
}
