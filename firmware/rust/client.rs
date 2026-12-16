//! A workspace is a revocable client. The UART run survives replacement
//! and its partial stock frames must finish before the next control open.
#![forbid(unsafe_code)]
use crate::snapshots::ClientView;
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

pub(super) fn begin(active: &ClientView, id: &Id, profile: &Id) -> u8 {
    if active.booted == 0 {
        return BOOT_FAILED;
    }
    if id[0] == 0
        || id[64] != 0
        || !matches(profile, &active.profile)
        || (active.id[0] != 0 && !matches(&active.id, id))
    {
        return PROFILE_MISMATCH;
    }
    if active.id[0] != 0 { ATTACHED } else { ATTACH }
}

// All edges advance toward a terminal receipt. No platform frame stays
// live across a transition or callback into the interpreter.
pub(super) fn next(op: u8, receipt: u32) -> u8 {
    match op {
        ATTACH => CAPTURE,
        CAPTURE => SET_ID,
        SET_ID => INSTALL,
        INSTALL if receipt != 0 => BEGIN_RUN,
        INSTALL | BEGIN_RUN => START_DATA,
        START_DATA if receipt == 0 => UNINSTALL,
        UNINSTALL => CANCEL_RUN,
        CANCEL_RUN => ROLLBACK_ID,
        ROLLBACK_ID => START_FAILED,
        START_DATA => START_BREW,
        // A data-only workspace still works when brew is unavailable.
        START_BREW => ATTACHED,
        DETACH if receipt == 0 => DETACHED,
        DETACH => WITHDRAW,
        WITHDRAW => INVALIDATE,
        INVALIDATE => REVOKE,
        REVOKE => RESET,
        RESET if matches!(receipt, RESET_OK | RESET_UNAVAILABLE) => RELEASE,
        RELEASE => SETTLE,
        SETTLE if receipt != 0 => DRAIN,
        DRAIN if receipt != 0 => CLEAR,
        CLEAR => DROP_ID,
        DROP_ID => DETACHED,
        _ => DENIED,
    }
}
