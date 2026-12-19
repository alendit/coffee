//! Worker startup runs on the attaching thread. Each platform call ends
//! before the next instruction. Only a successful handoff transfers a lease.
#![forbid(unsafe_code)]

use core::{ffi::c_void, ptr::NonNull};
include!(concat!(env!("OUT_DIR"), "/boot_commands.rs"));

pub(super) type Handle = Option<NonNull<c_void>>;

#[repr(C)]
pub(super) struct Command {
    resource: Handle,
    events: Handle,
    jobs: Handle,
    logs: Handle,
    ota: Handle,
    cold: bool,
}

impl Command {
    pub(super) fn handoff(&mut self, op: u8) -> Handle {
        if op == STARTED {
            self.resource.take()
        } else {
            None
        }
    }
}

#[derive(Default)]
struct Queue {
    items: Handle,
    queue: Handle,
}

// The all-zero representation is an unused owner. The resume point only
// advances after a worker has actually accepted its preallocated context.
#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
enum Resume {
    Fresh = 0,
    Gate,
    Reader,
    Display,
    Running,
}

const _: () = assert!(Resume::Fresh as u8 == 0);

pub(super) struct Startup {
    captures: Queue,
    events: Queue,
    jobs: Queue,
    logs: Handle,
    ota: Handle,
    shots: Handle,
    brew: Handle,
    telemetry: Handle,
    resume: Resume,
    operation: u8,
}

const _: () = assert!(
    size_of::<Startup>() <= 16 * size_of::<usize>() && align_of::<Startup>() <= align_of::<usize>()
);

impl Queue {
    fn discard(&mut self, command: &mut Command) -> Option<u8> {
        // FreeRTOS can still read the item array until the queue is deleted.
        if let Some(q) = self.queue.take() {
            command.resource = Some(q);
            return Some(DELETE_QUEUE);
        }
        command.resource = self.items.take();
        command.resource.map(|_| FREE)
    }
}

impl Startup {
    // All drops are infallible board operations. Consume each token before
    // issuing the operation, never use a published queue for cleanup.
    fn discard(&mut self, command: &mut Command) -> u8 {
        for (resource, op) in [
            (&mut self.telemetry, DROP_TELEMETRY),
            (&mut self.brew, DROP_BREW),
            (&mut self.shots, DROP_SHOTS),
            (&mut self.ota, DELETE_QUEUE),
            (&mut self.logs, DELETE_QUEUE),
        ] {
            if let Some(token) = resource.take() {
                command.resource = Some(token);
                return op;
            }
        }
        for queue in [&mut self.jobs, &mut self.events, &mut self.captures] {
            if let Some(op) = queue.discard(command) {
                return op;
            }
        }
        FAILED
    }

    fn advance(&mut self, cmd: &mut Command, ok: bool) -> u8 {
        let handle = cmd.resource.take();
        match self.operation {
            IDLE => {
                cmd.cold = self.resume != Resume::Running;
                INIT
            }
            INIT => CAPTURE_LOCK,
            CAPTURE_LOCK if !ok => FAILED,
            CAPTURE_LOCK => UI,
            // UI storage and editing are optional even on reattachment.
            UI => UI_LOCK,
            UI_LOCK => match self.resume {
                Resume::Fresh => WAKE,
                Resume::Gate => GATE,
                Resume::Reader => {
                    cmd.resource = self.telemetry;
                    READER
                }
                Resume::Display => DISPLAY,
                Resume::Running => READY,
            },
            WAKE if !ok => FAILED,
            WAKE => RING,
            RING if !ok => FAILED,
            RING => LOAD_TARGET,
            LOAD_TARGET => RESET_DISPLAY,
            RESET_DISPLAY => CAPTURE_ITEMS,
            FREE | DELETE_QUEUE | DROP_TELEMETRY | DROP_BREW | DROP_SHOTS | UNBIND => {
                self.discard(cmd)
            }
            CAPTURE_ITEMS..=TELEMETRY if !ok || handle.is_none() => self.discard(cmd),
            CAPTURE_ITEMS => {
                self.captures.items = handle;
                cmd.resource = handle;
                CAPTURES
            }
            CAPTURES => {
                self.captures.queue = handle;
                EVENT_ITEMS
            }
            EVENT_ITEMS => {
                self.events.items = handle;
                cmd.resource = handle;
                EVENTS
            }
            EVENTS => {
                self.events.queue = handle;
                JOB_ITEMS
            }
            JOB_ITEMS => {
                self.jobs.items = handle;
                cmd.resource = handle;
                JOBS
            }
            JOBS => {
                self.jobs.queue = handle;
                LOGS
            }
            LOGS => {
                self.logs = handle;
                OTA
            }
            OTA => {
                self.ota = handle;
                SHOTS
            }
            SHOTS => {
                self.shots = handle;
                cmd.resource = handle;
                JSON
            }
            // The JSON arena belongs to the shot storage allocation.
            JSON => BREW,
            BREW => {
                self.brew = handle;
                TELEMETRY
            }
            TELEMETRY => {
                self.telemetry = handle;
                cmd.events = self.events.queue;
                cmd.jobs = self.jobs.queue;
                cmd.logs = self.logs;
                cmd.ota = self.ota;
                BIND
            }
            BIND => {
                // Optional diagnostics may degrade without preventing control
                // startup. No producer can check out a row before publication.
                #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
                crate::storage::resources::prepare();
                cmd.resource = self.shots;
                STORAGE
            }
            STORAGE if !ok => {
                #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
                crate::storage::resources::rollback();
                UNBIND
            }
            STORAGE => {
                #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
                crate::storage::resources::publish();
                // Storage can be scheduled before task creation returns.
                // Its queues and PSRAM must never appear in a later rollback.
                self.shots = None;
                self.logs = None;
                self.ota = None;
                self.events = Queue::default();
                self.jobs = Queue::default();
                cmd.resource = self.captures.queue;
                self.captures = Queue::default();
                self.resume = Resume::Gate;
                PUBLISH
            }
            PUBLISH => GATE,
            GATE if !ok => FAILED,
            GATE => {
                self.resume = Resume::Reader;
                cmd.resource = self.telemetry;
                READER
            }
            READER if !ok => FAILED,
            READER => {
                self.telemetry = None;
                WAIT_FIRST
            }
            WAIT_FIRST => WAIT_READY,
            WAIT_READY => TOUCH,
            // A missing touch device degrades input but not display or control.
            TOUCH => {
                self.resume = Resume::Display;
                DISPLAY
            }
            DISPLAY if !ok => FAILED,
            DISPLAY => PUMP,
            PUMP => {
                self.resume = Resume::Running;
                cmd.resource = self.brew.take();
                STARTED
            }
            STARTED => READY,
            _ => FAILED,
        }
    }

    pub(super) fn next(&mut self, cmd: &mut Command, ok: bool) -> u8 {
        let op = self.advance(cmd, ok);
        self.operation = if matches!(op, READY | FAILED) {
            IDLE
        } else {
            op
        };
        op
    }
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
impl crate::boot_adapter::Binding<'_> {
    pub(super) fn bind(mut self, capacity: u32, now: u64) {
        // Only a cold start or a retry before storage publication gets
        // here. Reattaching the workspace must preserve the live selection.
        let (brew, steam, _) = self.targets();
        self.machine.target_temperature_c = brew;
        self.machine.steam_target_temperature_c = steam;
        self.machine.sample_age_ms = u32::MAX;
        self.machine.unavailable();
        self.readings.reset_input();
        self.pump.bind(self.recipes);
        self.bind_storage();
        self.status.shot_queue_depth = 0;
        self.status.shot_queue_capacity = capacity;
        self.status.shot_queue_last_drop_event = 0;
        self.status.shot_queue_last_drop_us = 0;
        self.take_wake();
        self.status.touch_input_available = 0;
        self.status.touch_events_overwritten = 0;
        self.bind_telemetry(now);
    }
}
