//! A workspace is a revocable client. The UART run survives replacement
//! and its partial stock frames must finish before the next control open.
#![forbid(unsafe_code)]
use crate::client_adapter::*;

const EMPTY: Id = [0; 65];
const RESET_OK: u32 = 0;
const RESET_UNAVAILABLE: u32 = 3;

#[repr(u32)]
pub(super) enum Attach {
    Attached,
    BootFailed,
    ProfileMismatch,
    StartFailed,
}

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

fn withdraw() {
    coffee_client_install(&EMPTY, &mut 0);
    coffee_client_invalidate();
}

pub(super) fn attach(id: &Id, profile: &Id) -> Attach {
    let Some(active) = snapshot() else {
        return Attach::BootFailed;
    };
    if id[0] == 0
        || id[64] != 0
        || !matches(profile, &active.profile)
        || (active.id[0] != 0 && !matches(&active.id, id))
    {
        return Attach::ProfileMismatch;
    }
    if active.id[0] != 0 {
        return Attach::Attached;
    }
    coffee_client_load_capture();
    coffee_client_identity(id);
    let mut generation = 0;
    if coffee_client_install(id, &mut generation) {
        coffee_client_begin_run(generation);
    }
    if !coffee_data_plane_start() {
        withdraw();
        coffee_client_identity(&EMPTY);
        return Attach::StartFailed;
    }
    // A data-only workspace remains usable if brew is unavailable.
    coffee_brew_runtime_start();
    Attach::Attached
}

pub(super) fn detach() -> bool {
    if !coffee_client_booted() {
        return true;
    }
    withdraw();
    coffee_client_revoke();
    if !matches!(coffee_client_reset(), RESET_OK | RESET_UNAVAILABLE) {
        return false;
    }
    coffee_data_plane_release_pump_control();
    if !coffee_client_settled() || !coffee_client_drop_control() {
        return false;
    }
    coffee_client_clear_receipts();
    coffee_client_identity(&EMPTY);
    true
}
