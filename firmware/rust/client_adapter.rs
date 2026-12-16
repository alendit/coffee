//! Synchronous board operations. Both identity inputs are initialized,
//! NUL-terminated copies on the caller's stack. No interpreter pointer crosses.
use crate::client;
pub(super) type Id = [u8; 65];

#[repr(C)]
pub(super) struct Snapshot {
    pub(super) id: Id,
    pub(super) profile: Id,
}

unsafe extern "C" {
    pub(super) safe fn coffee_client_booted() -> bool;
    safe fn coffee_client_snapshot(out: &mut Snapshot);
    pub(super) safe fn coffee_client_load_capture();
    pub(super) safe fn coffee_client_identity(id: &Id);
    pub(super) safe fn coffee_client_install(id: &Id, generation: &mut u32) -> bool;
    pub(super) safe fn coffee_client_begin_run(generation: u32);
    pub(super) safe fn coffee_data_plane_start() -> bool;
    pub(super) safe fn coffee_brew_runtime_start() -> bool;
    pub(super) safe fn coffee_client_invalidate();
    pub(super) safe fn coffee_client_revoke();
    pub(super) safe fn coffee_client_reset() -> u32;
    pub(super) safe fn coffee_data_plane_release_pump_control();
    pub(super) safe fn coffee_client_settled() -> bool;
    pub(super) safe fn coffee_client_drop_control() -> bool;
    pub(super) safe fn coffee_client_clear_receipts();
}

pub(super) fn snapshot() -> Option<Snapshot> {
    if !coffee_client_booted() {
        return None;
    }
    let mut view = Snapshot {
        id: [0; 65],
        profile: [0; 65],
    };
    coffee_client_snapshot(&mut view);
    Some(view)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_machine_attach(id: &Id, profile: &Id) -> client::Attach {
    client::attach(id, profile)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_machine_detach() -> bool {
    client::detach()
}
