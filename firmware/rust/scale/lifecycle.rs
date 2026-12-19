//! Scale manager state. The callback and timer adapters hand in the time
//! sampled before taking owner_mux. No operation here calls a driver.
#![forbid(unsafe_code)]

pub(super) mod discovery;
pub(super) mod link;
pub(super) mod notification;

const DISABLED: u32 = 0;
const QUEUED: u32 = 1;
const STARTING: u32 = 2;
const HOST_SYNC: u32 = 3;
const SCANNING: u32 = 4;
const SELECTABLE: u32 = 5;
const CONNECTING: u32 = 6;
pub(super) const DISCOVERING: u32 = 7;
pub(super) const SUBSCRIBING: u32 = 8;
pub(super) const READY: u32 = 9;
const RECONNECTING: u32 = 10;
pub(super) const FAILED: u32 = 11;

const NONE: u32 = 0;
const MANAGER_TASK: u32 = 1;
const NIMBLE_INIT: u32 = 2;
const HOST_TASK: u32 = 3;
pub(super) const SYNC_STAGE: u32 = 4;
pub(super) const SCAN_STAGE: u32 = 5;
pub(super) const CONNECT_STAGE: u32 = 6;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) const MTU_EXCHANGE: u32 = 7;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) const CONNECT_CALL: u32 = 14;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) const CONNECT_EVENT: u32 = 15;
pub(super) const SERVICE: u32 = 8;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) const CHARACTERISTICS: u32 = 9;
pub(super) const CCCD: u32 = 10;
pub(super) const SUBSCRIBE: u32 = 11;
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) const NOTIFY_STAGE: u32 = 12;
pub(super) const STARTUP_US: u64 = 15_000_000;

#[derive(Clone, Copy)]
#[repr(C)]
pub(super) struct Status {
    pub(super) state: u32,
    pub(super) stage: u32,
    error: i32,
    requested: bool,
    attempts: u8,
}

impl Status {
    fn fail(&mut self, stage: u32, error: i32) {
        if self.state != FAILED {
            self.state = FAILED;
            self.stage = stage;
            self.error = error;
        }
    }

    pub(super) fn transition(&mut self, next: u32, stage: u32) -> bool {
        match (self.state, next) {
            (SCANNING, SELECTABLE | CONNECTING | RECONNECTING | FAILED)
            | (SELECTABLE, SCANNING | CONNECTING | FAILED)
            | (CONNECTING, DISCOVERING | RECONNECTING | FAILED)
            | (DISCOVERING, SUBSCRIBING | RECONNECTING | FAILED)
            | (SUBSCRIBING, READY | RECONNECTING | FAILED)
            | (READY, CONNECTING | RECONNECTING)
            | (RECONNECTING, SCANNING | CONNECTING | SELECTABLE | FAILED) => (),
            _ => {
                self.fail(stage, -1);
                return false;
            }
        }
        if matches!(
            (self.state, next),
            (READY, RECONNECTING) | (SELECTABLE, CONNECTING) | (_, READY)
        ) {
            self.attempts = 0;
        }
        self.state = next;
        self.stage = stage;
        true
    }
}

#[derive(Clone, Copy)]
#[repr(C)]
pub(super) struct Snapshot {
    pub(super) status: Status,
    startup: u64,
    since: u64,
    runtime_stage: u32,
    runtime_error: i32,
}

// Queue saturation and candidate exhaustion are different events. Only a
// missed non-advertisement breaks link continuity. The wake consumes the
// recovery signal independently of the recorder consuming the time span.
#[derive(Clone, Copy)]
pub(super) struct Losses {
    pub callbacks: u32,
    pub advertisements: u32,
    critical: u32,
    first: u64,
    last: u64,
    pending: bool,
}

impl Losses {
    const NEW: Self = Self {
        callbacks: 0,
        advertisements: 0,
        critical: 0,
        first: 0,
        last: 0,
        pending: false,
    };

    pub fn advertisement(&mut self) {
        self.advertisements = self.advertisements.wrapping_add(1);
    }

    pub fn missed(&mut self, advertisement: bool, at: u64) {
        self.callbacks = self.callbacks.wrapping_add(1);
        if advertisement {
            self.advertisement();
            return;
        }
        self.pending = true;
        self.critical = self.critical.wrapping_add(1);
        if self.first == 0 {
            self.first = at;
        }
        self.last = at;
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub fn take_overrun(&mut self) -> bool {
        core::mem::take(&mut self.pending)
    }

    pub fn detach(&mut self, cursor: &mut u32, first: &mut u64, last: &mut u64) {
        if *cursor != self.critical {
            *cursor = self.critical;
            *first = core::mem::take(&mut self.first);
            *last = core::mem::take(&mut self.last);
        }
    }
}

pub(super) struct Owner {
    pub(super) link: link::Link,
    pub(super) probe: super::probe::Probe,
    pub(super) readback: super::probe::Readback,
    pub(super) probe_mtu: u16,
    pub(super) probe_cccd: u16,
    pub(super) notifications: notification::Counters,
    pub(super) losses: Losses,
    pub(super) search: discovery::Discovery,
    pub(super) view: Snapshot,
    retry: Option<u64>,
    pending: Option<core::num::NonZeroU32>,
    // A selected peer may change while termination is in flight.
    // Attribute outgoing commands and the last samples to the actual link.
    dialing: Option<discovery::Peer>,
    connected: Option<discovery::Peer>,
}

impl Owner {
    pub(super) const NEW: Self = Self {
        link: link::Link::NEW,
        probe: super::probe::Probe::EMPTY,
        readback: super::probe::Readback::EMPTY,
        probe_mtu: 0,
        probe_cccd: 0,
        notifications: notification::Counters::NEW,
        losses: Losses::NEW,
        search: discovery::Discovery::NEW,
        view: Snapshot {
            status: Status {
                state: DISABLED,
                stage: NONE,
                error: 0,
                requested: false,
                attempts: 0,
            },
            startup: 0,
            since: 0,
            runtime_stage: NONE,
            runtime_error: 0,
        },
        retry: None,
        pending: None,
        dialing: None,
        connected: None,
    };

    pub(super) fn observe(&mut self, generation: u32, candidate: &discovery::Candidate) -> bool {
        let accepted = self.search.observe(generation, candidate);
        if !accepted {
            self.losses.advertisement();
        }
        accepted
    }

    pub(super) fn report(&mut self, stage: u32, error: i32) {
        self.view.runtime_stage = stage;
        self.view.runtime_error = error;
    }

    pub(super) fn request(&mut self, now: u64) -> bool {
        if self.view.status.state != DISABLED {
            return false;
        }
        let selected = self.search.selected();
        *self = Self {
            losses: self.losses,
            ..Self::NEW
        };
        if let Some(peer) = selected {
            self.configure(peer);
        }
        self.view.status.requested = true;
        self.view.status.state = QUEUED;
        self.view.startup = now;
        self.view.since = now;
        true
    }

    // Only the creating thread calls this after disposing of unclaimed
    // queues and the timer. A live manager cannot be reset by a retry.
    pub(super) fn start_error(&mut self, error: i32, now: u64) {
        if self.view.status.state != QUEUED
            && !(self.view.status.state == FAILED && self.view.status.stage == MANAGER_TASK)
        {
            return;
        }
        let selected = self.search.selected();
        *self = Self {
            losses: self.losses,
            ..Self::NEW
        };
        if let Some(peer) = selected {
            self.configure(peer);
        }
        self.view.status.stage = MANAGER_TASK;
        self.view.status.error = error;
        self.view.since = now;
        self.report(MANAGER_TASK, error);
    }

    pub(super) fn remaining(&self, now: u64) -> u64 {
        self.view
            .startup
            .saturating_add(STARTUP_US)
            .saturating_sub(now)
            .max(1)
    }

    pub(super) fn expire(&mut self, now: u64, error: i32) -> bool {
        if !matches!(self.view.status.state, QUEUED | STARTING | HOST_SYNC)
            || now.saturating_sub(self.view.startup) < STARTUP_US
        {
            return false;
        }
        let stage = self.view.status.stage;
        self.fail(if stage == NONE { MANAGER_TASK } else { stage }, error);
        true
    }

    fn entered(&mut self, state: u32, stage: u32, now: u64) {
        self.view.status.state = state;
        self.view.status.stage = stage;
        self.view.since = now;
    }

    pub(super) fn begin(&mut self, now: u64) -> bool {
        if self.view.status.state != QUEUED {
            return false;
        }
        self.entered(STARTING, NIMBLE_INIT, now);
        true
    }

    pub(super) fn host_allowed(&self) -> bool {
        self.view.status.state == STARTING && self.view.status.stage == HOST_TASK
    }

    pub(super) fn result(&mut self, host: bool, result: i32, now: u64) -> bool {
        let stage = if host { HOST_TASK } else { NIMBLE_INIT };
        if self.view.status.state != STARTING || self.view.status.stage != stage {
            return false;
        }
        if result != 0 {
            self.fail(stage, result);
            return false;
        }
        if host {
            self.entered(HOST_SYNC, SYNC_STAGE, now);
        } else {
            self.entered(STARTING, HOST_TASK, now);
        }
        true
    }

    pub(super) fn sync(&mut self, now: u64) -> bool {
        if self.view.status.state != HOST_SYNC {
            return false;
        }
        let next = if self.search.selected().is_some() {
            RECONNECTING
        } else {
            SCANNING
        };
        self.entered(next, SCAN_STAGE, now);
        true
    }

    pub(super) fn discovery(&mut self, stage: u32, now: u64) {
        self.link.discover(stage);
        if self.view.status.state == DISCOVERING && (SERVICE..=CCCD).contains(&stage) {
            self.entered(DISCOVERING, stage, now);
        }
    }

    pub(super) fn fail(&mut self, stage: u32, error: i32) {
        self.view.status.fail(stage, error);
        self.link.reset();
        self.probe_clear(true);
        self.search.stop();
        self.connected = None;
        self.clear_attempt();
        self.report(stage, error);
        self.cancel();
    }

    pub(super) fn transition(&mut self, next: u32, stage: u32, now: u64) -> bool {
        if self.view.status.transition(next, stage) {
            if next == SUBSCRIBING {
                self.link.phase = link::Phase::Subscribe;
            }
            self.view.since = now;
            true
        } else {
            self.clear_attempt();
            self.connected = None;
            self.search.stop();
            self.link.reset();
            self.probe_clear(true);
            self.report(stage, self.view.status.error);
            self.cancel();
            false
        }
    }

    pub(super) fn reconnect(&mut self, error: i32, now: u64) -> bool {
        let s = self.view.status;
        if s.state == FAILED {
            return false;
        }
        self.clear_attempt();
        if s.state != RECONNECTING {
            let stage = if matches!(s.stage, NONE | SUBSCRIBE) {
                CONNECT_STAGE
            } else {
                s.stage
            };
            if !self.transition(RECONNECTING, stage, now) {
                if error != 0 {
                    self.report(stage, error);
                }
                return false;
            }
        }
        if error != 0 {
            self.report(self.view.status.stage, error);
        }
        true
    }

    pub(super) fn begin_attempt(&mut self, generation: u32) -> bool {
        let Some(next) = core::num::NonZeroU32::new(generation) else {
            return false;
        };
        if self.view.status.state != CONNECTING || self.pending.is_some() {
            return false;
        }
        self.link.begin_mtu();
        self.pending = Some(next);
        true
    }

    pub(super) fn current(&self, generation: u32) -> bool {
        self.pending.is_some_and(|id| id.get() == generation)
    }

    pub(super) fn take(&mut self, generation: u32, success: bool) -> bool {
        if !self.current(generation) {
            return false;
        }
        if success {
            self.connected = self.dialing;
        }
        self.clear_attempt();
        true
    }

    fn clear_attempt(&mut self) {
        self.pending = None;
        self.dialing = None;
    }

    pub(super) fn schedule(&mut self, now: u64) -> u64 {
        let s = &mut self.view.status;
        if s.state != RECONNECTING {
            self.retry = None;
            return 0;
        }
        s.attempts = s.attempts.saturating_add(1).min(3);
        let delay = match s.attempts {
            1 => 500_000,
            2 => 1_500_000,
            _ => 30_000_000,
        };
        let at = now.saturating_add(delay);
        self.retry = Some(at);
        at
    }

    pub(super) fn cancel(&mut self) {
        self.retry = None;
    }
    pub(super) fn deadline(&self) -> u64 {
        self.retry.unwrap_or(u64::MAX)
    }
    pub(super) fn due(&mut self, now: u64) -> bool {
        if self.view.status.state != RECONNECTING || self.retry.is_none_or(|at| now < at) {
            return false;
        }
        self.cancel();
        true
    }
}

const _: () = assert!(size_of::<Status>() == 16 && size_of::<Snapshot>() == 40);
