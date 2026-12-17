//! A workspace is a revocable client. The UART run survives replacement
//! and its partial stock frames must finish before the next control open.
#![forbid(unsafe_code)]
include!(concat!(env!("OUT_DIR"), "/client_commands.rs"));

pub(super) type Id = [u8; 65];
const RESET_OK: u32 = 0;
const RESET_UNAVAILABLE: u32 = 3;

fn matches(a: &Id, b: &Id) -> bool {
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
pub(super) struct Client {
    id: Id,
    phase: u8,
}

const _: () = assert!(size_of::<Client>() == 66 && align_of::<Client>() == 1);

impl Client {
    pub(super) fn begin(&mut self, booted: bool, profile: &Id, id: &Id, expected: &Id) -> u8 {
        if !booted {
            return BOOT_FAILED;
        }
        if id[0] == 0 || id[64] != 0 || !matches(profile, expected) {
            return PROFILE_MISMATCH;
        }
        if self.accepts(id) {
            return ATTACHED;
        }
        if self.id[0] != 0 || !matches!(self.phase, ATTACHED | DETACHED | START_FAILED) {
            return PROFILE_MISMATCH;
        }
        self.id = *id;
        self.phase = CAPTURE;
        self.phase
    }

    pub(super) fn present(&self) -> bool {
        self.id[0] != 0 && matches!(self.phase, BEGIN_RUN | START_DATA | START_BREW | ATTACHED)
    }
    pub(super) fn accepts(&self, id: &Id) -> bool {
        self.phase == ATTACHED && self.id[0] != 0 && matches(&self.id, id)
    }
    pub(super) fn snapshot(&self, out: &mut Id) {
        *out = if self.present() { self.id } else { [0; 65] };
    }
    pub(super) fn running(
        &self,
        lifecycle: u8,
        committed: bool,
        stopping: bool,
        fault: u8,
    ) -> bool {
        self.phase == ATTACHED
            && self.id[0] != 0
            && lifecycle == 2
            && committed
            && !stopping
            && fault == 0
    }

    pub(super) fn detach(&mut self, booted: bool) -> u8 {
        // Withdraw before the first potentially blocking operation. A failed
        // drain leaves no authority and cannot be bypassed by reattaching.
        self.id = [0; 65];
        self.phase = if booted { INVALIDATE } else { DETACHED };
        self.phase
    }

    pub(super) fn next(&mut self, op: u8, receipt: u32) -> u8 {
        if op != self.phase {
            return DENIED;
        }
        self.phase = match op {
            CAPTURE => SET_ID,
            SET_ID => INSTALL,
            INSTALL if receipt != 0 => BEGIN_RUN,
            INSTALL | BEGIN_RUN => START_DATA,
            START_DATA if receipt == 0 => {
                self.id = [0; 65];
                CANCEL_RUN
            }
            CANCEL_RUN => ROLLBACK_ID,
            ROLLBACK_ID => START_FAILED,
            START_DATA => START_BREW,
            // A data-only workspace still works when brew is unavailable.
            START_BREW => ATTACHED,
            INVALIDATE => REVOKE,
            REVOKE => RESET,
            RESET if matches!(receipt, RESET_OK | RESET_UNAVAILABLE) => RELEASE,
            RELEASE => SETTLE,
            SETTLE if receipt != 0 => DRAIN,
            DRAIN if receipt != 0 => CLEAR,
            CLEAR => DROP_ID,
            DROP_ID => DETACHED,
            _ => DENIED,
        };
        self.phase
    }
}
