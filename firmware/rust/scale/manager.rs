//! The manager is the only consumer of both radio queues and the raw
//! notification ring. No mutex is held while decoding or recording.
#![forbid(unsafe_code)]
mod callback;
mod link;
use super::gatt::Gatt;
use super::lifecycle_adapter::manager as with_lifecycle;
use super::manager_adapter::Driver;
use super::{CAPACITY, Event, Processor, RawFrame, publication, record};
use crate::recorder::constants::{
    SCALE_QUALITY, SCALE_REASON_CALLBACK_LOSS, SCALE_REASON_HANDOFF_LOSS,
};
use crate::snapshots::RadioTurn;
include!(concat!(env!("OUT_DIR"), "/radio_commands.rs"));

pub(super) type Batch = [RawFrame; CAPACITY];
struct Manager<'a> {
    driver: &'a Driver,
    turn: &'a mut RadioTurn,
    processor: &'a mut Processor,
    gatt: Gatt,
}

fn wait_ms(now: u64, wake: u64) -> u32 {
    if wake == u64::MAX {
        return u32::MAX;
    }
    wake.saturating_sub(now).div_ceil(1000).min(u32::MAX as u64) as u32
}

impl Manager<'_> {
    fn io(&mut self, op: u8) -> i32 {
        self.driver.service(op, self.turn, None, None)
    }

    fn startup(&mut self, op: u8) -> i32 {
        self.driver.startup(op, self.turn)
    }

    fn start(&mut self) -> bool {
        self.startup(BEGIN);
        let now = self.turn.now_us;
        if !with_lifecycle(|owner| owner.begin(now)) {
            return false;
        }
        let status = self.startup(INIT);
        if !self.start_result(false, status) {
            return false;
        }
        // An independent timer may have expired between the successful
        // result and creation of the NimBLE host task.
        self.startup(FENCE);
        let now = self.turn.now_us;
        let timeout = self.turn.config.timeout;
        if !with_lifecycle(|owner| !owner.expire(now, timeout) && owner.host_allowed()) {
            return false;
        }
        let status = self.startup(HOST_START);
        self.start_result(true, status)
    }

    fn start_result(&mut self, host: bool, status: i32) -> bool {
        self.startup(FENCE);
        let now = self.turn.now_us;
        let timeout = self.turn.config.timeout;
        with_lifecycle(|owner| !owner.expire(now, timeout) && owner.result(host, status, now))
    }

    #[inline(never)]
    fn timer(&mut self, write: bool) {
        self.io(CLOCK);
        let command = super::lifecycle_adapter::timer_turn(self.turn, write);
        if command == 0 {
            return;
        }
        let status = self.io(TIMER_WRITE);
        if status != 0 {
            self.io(CLOCK);
            super::lifecycle_adapter::write_error(
                self.turn.link.generation,
                command,
                status,
                self.turn.now_us,
            );
        }
    }

    fn drain(&mut self, operation: u8, limit: u8) {
        // A producer can refill a queue while it is drained. Give every
        // source one queue capacity per wake, then re-arm if still busy.
        for _ in 0..limit {
            self.turn.dial = 0;
            self.turn.link.kind = 0;
            self.turn.source.kind = 0;
            self.turn.sequence = self.processor.latest.sequence;
            if self.io(operation) == 0 {
                break;
            }
            if operation == REQUEST && !self.request() {
                break;
            }
            self.callback();
            self.link();
            if self.turn.dial != 0 {
                self.dial();
            }
        }
    }

    fn record(&mut self, event: &Event) {
        self.driver.service(RECORD, self.turn, None, Some(event));
    }

    fn report_loss(&mut self, reason: u8, first: u64, last: u64, count: u32) {
        if count == 0 {
            return;
        }
        self.record(&Event {
            kind: SCALE_QUALITY,
            reason,
            quality_flags: super::quality::flags(reason),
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

    // Keep sample and publication scratch off the stack during callback
    // dispatch. Both use a detached event but never at the same time.
    #[inline(never)]
    fn take_samples(&mut self, batch: &mut Batch) {
        let lost = self.turn.lost;
        let dropped = self.turn.dropped;
        let count = self.driver.service(DETACH, self.turn, Some(batch), None);
        // The pipeline has released its lock. Consume the callback loss
        // interval and its peer identity together before recording either loss.
        with_lifecycle(|owner| {
            let turn = &mut self.turn;
            owner.losses.detach(
                &mut turn.dropped,
                &mut turn.callback_first,
                &mut turn.callback_last,
            );
            turn.generation = owner.link_view().generation;
            owner.peer(&mut turn.address_type, &mut turn.address);
        });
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
        let published = publication::publish(&self.processor.latest);
        if let Some(event) = publication::observe_tare(&published, self.turn.now_us) {
            self.record(&event);
        }
    }

    fn run(&mut self, batch: &mut Batch) {
        if !self.start() {
            with_lifecycle(|owner| owner.probe_clear(true));
            self.startup(PARK);
            return;
        }
        loop {
            self.io(DEADLINES);
            let deadline = super::lifecycle_adapter::deadline()
                .min(self.turn.trace_deadline)
                .min(self.gatt.deadline());
            self.turn.wait_ms = wait_ms(self.turn.now_us, deadline);
            let wake = self.io(WAIT);
            if wake < 0 {
                break;
            }
            let error = self.turn.config.no_memory;
            if super::lifecycle_adapter::overrun(error) {
                self.lose_tare(error);
                with_lifecycle(|owner| owner.fail(super::lifecycle::NOTIFY_STAGE, error));
                continue;
            }
            self.timer(true);
            self.drain(REQUEST, REQUESTS);
            self.timer(false);
            self.drain(CALLBACK, CALLBACKS);
            self.timer(false);
            self.expire();
            self.take_samples(batch);
            self.timer(true);
            self.io(if super::lifecycle_adapter::write_pending() {
                REARM_CALLBACKS
            } else {
                REARM
            });
        }
    }
}

#[inline(always)]
pub(super) fn run(
    driver: &Driver,
    turn: &mut RadioTurn,
    batch: &mut Batch,
    processor: &mut Processor,
) {
    let mut manager = Manager {
        driver,
        turn,
        processor,
        gatt: Gatt::default(),
    };
    manager.run(batch);
}

#[cfg(not(target_arch = "xtensa"))]
pub(super) fn host_tare(driver: &Driver, turn: &mut RadioTurn, loss: i32) {
    let mut processor = Processor::default();
    let mut manager = Manager {
        driver,
        turn,
        processor: &mut processor,
        gatt: Gatt::default(),
    };
    if loss == 0 {
        manager.submit_tare();
    } else {
        manager.lose_tare(loss);
    }
}
