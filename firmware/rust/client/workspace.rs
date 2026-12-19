//! A workspace is a revocable client. The UART run survives replacement
//! and its partial stock frames must finish before the next control open.
#![forbid(unsafe_code)]
use super::{Id, Session};
use crate::client_adapter::workspace as port;
use crate::transport::lifecycle::{FAULT, RUNNING, STOPPED};
include!(concat!(env!("OUT_DIR"), "/client_commands.rs"));

// Reset never varies between clients. Keep the whole command off the
// workspace stack, including the recipe and controller settings.
static RESET: crate::snapshots::Command = crate::snapshots::Command {
    kind: crate::brew::CMD_RESET,
    ..crate::snapshots::Command::EMPTY
};
const RESET_OK: u32 = 0;
const RESET_UNAVAILABLE: u32 = 3;
const EMPTY_ID: Id = [0; 65];

#[derive(Clone, Copy, PartialEq, Eq)]
enum Phase {
    Detached,
    Installing,
    Installed,
    Attached,
    Revoking,
}

fn matches<const N: usize>(a: &[u8; N], b: &[u8; N]) -> bool {
    for (&x, &y) in a.iter().zip(b) {
        if x != y {
            return false;
        }
        if x == 0 {
            return true;
        }
    }
    false
}

// A zeroed owner has no ID. Only a completed attach grants authority.
// The supervisor may prime the stop-input window during installation,
// before the first generated command can be accepted.
pub(crate) struct Client {
    id: Id,
    phase: Phase,
    last_session: Session,
}

impl Client {
    pub(crate) const EMPTY: Self = Self {
        id: [0; 65],
        phase: Phase::Detached,
        last_session: [0; 64],
    };

    pub(crate) fn retry(
        &self,
        booted: bool,
        state: u32,
        profile: &Id,
        id: &Id,
        expected: &Id,
    ) -> bool {
        booted && matches!(state, STOPPED | FAULT) && self.accepts(id) && matches(profile, expected)
    }

    pub(crate) fn may_open(&self, session: &Session, profile: &Id, id: &Id, expected: &Id) -> bool {
        self.accepts(id) && matches(profile, expected) && !matches(&self.last_session, session)
    }

    pub(crate) fn opened(&mut self, session: &Session) {
        // Keep the reuse fence across UART retries and client replacement.
        self.last_session = *session;
    }

    pub(crate) fn present(&self) -> bool {
        self.id[0] != 0 && matches!(self.phase, Phase::Installed | Phase::Attached)
    }
    fn accepts(&self, id: &Id) -> bool {
        self.phase == Phase::Attached && self.id[0] != 0 && matches(&self.id, id)
    }
    pub(crate) fn snapshot(&self) -> Id {
        if self.present() { self.id } else { [0; 65] }
    }
    pub(crate) fn running(&self, lifecycle: u8, run: &crate::transport::run::Run) -> bool {
        self.phase == Phase::Attached
            && self.id[0] != 0
            && u32::from(lifecycle) == RUNNING
            && run.active() != 0
    }
}

// Either attachment or supervisor commit observes the other under the
// state lock. No lock spans the call into the data plane. A competing
// stop or detach can invalidate only the generation we just published.
fn begin_run(generation: u32) {
    let now = port::clock();
    let cutoff = crate::transport::capture::history::cutoff();
    port::begin(generation, now, cutoff);
    if !port::with_run(|client, run| client.present() && run.active() == generation) {
        port::invalidate(generation);
    }
}
pub(crate) fn read_stop_input(out: &mut crate::snapshots::StopInput) -> bool {
    let generation = port::with_run(|_, run| run.active());
    generation != 0
        && port::read(generation, out)
        && port::with_run(|_, run| run.active() == generation)
}

fn cancel_run() {
    port::invalidate(port::with_run(|_, run| run.generation()));
}
pub(crate) fn commit() -> bool {
    let (generation, attached) = port::with_run(|client, run| (run.commit(), client.present()));
    if generation == 0 {
        return false;
    }
    if attached {
        begin_run(generation);
    }
    true
}

impl Client {
    // Return a terminal result for a rejected or already attached client.
    fn reserve(&mut self, id: &Id, expected: &Id) -> Option<u8> {
        if !port::booted() {
            return Some(BOOT_FAILED);
        }
        if id[0] == 0 || id[64] != 0 || !matches(port::profile(), expected) {
            return Some(PROFILE_MISMATCH);
        }
        if self.accepts(id) {
            return Some(ATTACHED);
        }
        if self.phase != Phase::Detached {
            return Some(PROFILE_MISMATCH);
        }
        self.id = *id;
        self.phase = Phase::Installing;
        None
    }
}

pub(crate) fn attach(id: &Id, expected: &Id) -> u8 {
    if let Some(result) = port::locked(|c| c.reserve(id, expected)) {
        return result;
    }
    let _ = crate::pump::state::capture::restore_setting();
    port::bind(id);
    // Either we see the committed run or the supervisor sees Installed.
    // The generation check in the stop-input handoff fences a later retry.
    let generation = port::with_run(|c, run| {
        c.phase = Phase::Installed;
        run.active()
    });
    if generation != 0 {
        begin_run(generation);
    }
    if !port::start_data() {
        port::locked(|c| {
            c.id = EMPTY_ID;
            c.phase = Phase::Revoking;
        });
        cancel_run();
        port::bind(&EMPTY_ID);
        port::locked(|c| c.phase = Phase::Detached);
        return START_FAILED;
    }
    // A data-only workspace still works when brew is unavailable.
    let mut task_create_failed = false;
    let _ = port::start_brew(&mut task_create_failed);
    port::locked(|c| c.phase = Phase::Attached);
    if task_create_failed {
        ATTACHED_BREW_CREATE_FAILED
    } else {
        ATTACHED
    }
}

fn revoke(reason: &core::ffi::CStr, source: &core::ffi::CStr) {
    let Some(id) = crate::control::Core::session_snapshot() else {
        return;
    };
    if id[0] != 0 {
        port::revoke(&id, reason, source);
    }
    port::control(|core, ledger| {
        core.revoke_runtime(&id, ledger);
        true
    });
}

// Never call another owner while the UART state lock is held. A second
// fault still wakes the supervisor but cannot overwrite the first code.
pub(crate) fn stop_workers(code: u8) {
    let generation = port::stop(code);
    port::invalidate(generation);
    if code == 0 {
        revoke(c"uart_stopped", c"coffee_uart.request_workers_stop");
    } else {
        let mut reason = *b"uart_worker_fault_000\0";
        let mut at = b"uart_worker_fault_".len();
        if code >= 100 {
            reason[at] = b'0' + code / 100;
            at += 1;
        }
        if code >= 10 {
            reason[at] = b'0' + code / 10 % 10;
            at += 1;
        }
        reason[at] = b'0' + code % 10;
        reason[at + 1] = 0;
        let reason = core::ffi::CStr::from_bytes_until_nul(&reason).unwrap_or(c"uart_worker_fault");
        revoke(reason, c"coffee_uart.mark_worker_fault");
    }
    port::wake_stop(code != 0);
}

pub(crate) fn detach() -> bool {
    let booted = port::locked(|c| {
        c.id = EMPTY_ID;
        let booted = port::booted();
        c.phase = if booted {
            Phase::Revoking
        } else {
            Phase::Detached
        };
        booted
    });
    if !booted {
        return true;
    }
    // A failed reset or drain never grants authority to a replacement.
    cancel_run();
    revoke(
        c"runtime_soft_reset",
        c"coffee_uart.native_soft_reset_cleanup",
    );
    if !matches!(
        port::submit_reset(&RESET, BREW_WAIT_MS),
        RESET_OK | RESET_UNAVAILABLE
    ) {
        return false;
    }
    port::release();
    if !port::settle(3)
        || !port::control(|core, ledger| crate::control::clear_client(core, ledger))
        || !port::retire()
    {
        return false;
    }
    port::bind(&EMPTY_ID);
    port::locked(|c| c.phase = Phase::Detached);
    true
}
