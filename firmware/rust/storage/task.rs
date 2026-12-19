//! The single storage task owns the startup allocation until reboot.
//! Queue operations borrow disjoint parts of it for just one turn.
#![forbid(unsafe_code)]
use super::request_adapter::{now, restore::checkpoint};
use super::worker_adapter::{self as io, Workspace};

#[derive(Default)]
struct Activity {
    record: bool,
    operation: bool,
}
impl Activity {
    fn stored(&mut self) {
        self.operation = true;
        self.record = true;
    }
}

impl Workspace {
    fn optional(&self, mounted: bool) -> bool {
        // Requests still need unavailable receipts when unmounted.
        // Never hold the brew lock during a FreeRTOS queue operation.
        !mounted || (!crate::pump::state::storage_busy() && io::depth().unwrap_or(0) == 0)
    }

    #[inline(never)]
    fn event(&mut self, waiting: &mut bool) -> bool {
        let Some(event) = self.receive(waiting) else {
            return false;
        };
        super::health::operation(c"shot-record");
        event.deliver();
        true
    }

    #[inline(never)]
    pub(super) fn loss(&mut self) -> bool {
        // A missing event queue is distinct from an empty queue.
        if io::depth() != Some(0) || !self.recover_loss() {
            return false;
        }
        super::health::operation(c"shot-loss-recovery");
        true
    }

    #[inline(never)]
    pub(super) fn query(&mut self) -> bool {
        let Some(job) = self.request() else {
            return false;
        };
        super::health::operation(c"shot-query");
        job.run();
        true
    }

    #[inline(never)]
    fn drain(&mut self) -> Activity {
        let mut activity = Activity::default();
        let mut waiting = false;
        for _ in 0..4 {
            if !self.ready() || !self.event(&mut waiting) {
                break;
            }
            activity.stored();
        }
        if !self.ready() {
            return activity;
        }
        activity.operation |= self.loss();
        if !self.ready() || (!waiting && io::depth().unwrap_or(0) != 0) {
            return activity;
        }
        // If another close is waiting, advance the current fit first.
        // A query must never overlap the retained accumulator.
        if self.fitting() {
            super::health::operation(c"thermal-fit");
            self.fit();
            activity.stored();
        } else if self.query() {
            activity.stored();
        }
        activity
    }
}

pub(super) struct Storage {
    io: Workspace,
    volume: Option<super::media::Volume>,
    retry: u64,
    flush: u64,
}

impl Storage {
    #[cfg(not(target_arch = "xtensa"))]
    pub(super) fn finish(mut self) {
        self.io.logs().0.close();
        self.io.finish()
    }

    #[inline(always)]
    pub(super) fn start(mut io: Workspace) -> Self {
        checkpoint(c"storage_task_enter", c"enter", None);
        super::health::operation(c"storage-mount");
        let volume = io.mount(true);
        let mounted = volume.is_some();
        super::health::sample();
        if mounted {
            checkpoint(c"storage_initialization_returned", c"ok", None);
        } else {
            checkpoint(
                c"storage_initialization_returned",
                c"degraded",
                Some(c"storage initialization failed"),
            );
        }
        super::health::operation(if mounted {
            c"idle"
        } else {
            c"storage-degraded"
        });
        let at = now();
        Self {
            io,
            volume,
            retry: at.wrapping_add(5_000_000),
            flush: at.wrapping_add(1_000_000),
        }
    }

    #[inline(never)]
    pub(super) fn cycle(&mut self) {
        let io = &mut self.io;
        let mounted = self.volume.is_some();
        let mut work = Activity::default();
        if io.optional(mounted) {
            for _ in 0..4 {
                if !io.capture(mounted) {
                    break;
                }
                work.record = true;
                work.operation |= mounted;
            }
        }
        if mounted && io.ready() {
            let shots = io.drain();
            work.record |= shots.record;
            work.operation |= shots.operation;
        }
        if mounted && io.optional(true) && io.ready() {
            work.operation |= io.debug();
        }
        if io.optional(mounted) {
            let (writer, arena) = io.logs();
            work.operation |= writer.range(arena, mounted);
        }
        if io.optional(mounted) {
            work.operation |= super::resources::drain(mounted, io.logs().1);
        }
        work.operation |= io.ota(mounted);
        let at = now();
        if mounted {
            if at >= self.flush && io.optional(true) {
                super::health::operation(c"log-flush");
                io.logs().0.flush(false);
                self.flush = at.wrapping_add(1_000_000);
                work.operation = true;
            }
        } else if at >= self.retry {
            super::health::operation(c"storage-mount");
            self.volume = io.mount(false);
            super::health::sample();
            super::health::operation(if self.volume.is_some() {
                c"idle"
            } else {
                c"storage-degraded"
            });
            self.retry = now().wrapping_add(5_000_000);
            work.operation = true;
        }
        if let Some(volume) = self
            .volume
            .as_ref()
            .filter(|_| !io.ready() && at >= io.database_retry())
        {
            super::health::operation(c"shot-database-open");
            io.open(volume, false);
            work.operation = true;
        }
        if work.operation {
            super::health::sample();
            super::health::operation(c"idle");
        }
        if !work.record {
            io::wait();
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
pub(super) fn test_drain(io: &mut Workspace, mounted: bool) -> bool {
    mounted && io.ready() && io.drain().operation
}
