//! Only the workspace port calls these entries. The binding supplies
//! initialized fixed-size strings on its own stack for the entire call.
use super::{Client, Id};
use crate::control::{Core, RequestLedger};
use core::ffi::c_void;

unsafe extern "C" {
    fn coffee_uart_lock_state(enter: bool);
    fn coffee_workspace_profile() -> *const Id;
    fn coffee_workspace_bind(id: &Id);
    fn coffee_workspace_run(generation: &mut u32) -> bool;
    fn coffee_workspace_ledger() -> *mut c_void;
    fn coffee_signal_take() -> *mut c_void;
    fn coffee_signal_give(publish: bool);
    #[link_name = "coffee_workspace_booted"]
    pub(crate) safe fn booted() -> bool;
    #[link_name = "coffee_workspace_begin_run"]
    pub(crate) safe fn begin_run(generation: u32);
    #[link_name = "coffee_workspace_cancel_run"]
    pub(crate) safe fn cancel_run();
    #[link_name = "coffee_workspace_revoke"]
    pub(crate) safe fn revoke();
    #[link_name = "coffee_workspace_reset"]
    pub(crate) safe fn reset() -> u32;
    #[link_name = "coffee_data_plane_start"]
    pub(crate) safe fn start_data() -> bool;
    #[link_name = "coffee_brew_runtime_start"]
    pub(crate) safe fn start_brew(task_create_failed: &mut bool) -> bool;
    #[link_name = "coffee_data_plane_release_pump_control"]
    pub(crate) safe fn release();
    #[link_name = "coffee_signal_settle"]
    pub(crate) safe fn settle(mask: u8) -> bool;
}

pub(crate) fn locked<T>(op: impl FnOnce(&mut Client) -> T) -> T {
    // SAFETY: all readers use the same state lock and no borrow escapes.
    unsafe { coffee_uart_lock_state(true) };
    let value = unsafe { super::locked(op) };
    unsafe { coffee_uart_lock_state(false) };
    value
}

pub(crate) fn profile() -> &'static Id {
    // SAFETY: boot fills the fixed array once before the VM exists.
    unsafe { &*coffee_workspace_profile() }
}
pub(crate) fn run() -> Option<u32> {
    let mut generation = 0;
    unsafe { coffee_workspace_run(&mut generation) }.then_some(generation)
}
pub(crate) fn bind(id: &Id) {
    // SAFETY: the owner supplies a terminated ID. The data plane copies it.
    unsafe { coffee_workspace_bind(id) }
}

pub(crate) fn control(clear: impl FnOnce(&mut Core, &mut RequestLedger) -> bool) -> bool {
    // SAFETY: take grants exclusive access to both initialized objects.
    // The ledger is in internal RAM and the core in a separate PSRAM slot.
    let Some(core) = (unsafe { coffee_signal_take().cast::<Core>().as_mut() }) else {
        return false;
    };
    let ledger = unsafe { &mut *coffee_workspace_ledger().cast::<RequestLedger>() };
    let cleared = clear(core, ledger);
    unsafe { coffee_signal_give(cleared) };
    cleared
}
pub(crate) fn retire() -> bool {
    // SAFETY: the command ledger is also protected by the UART state lock.
    unsafe { coffee_uart_lock_state(true) };
    let result = unsafe { crate::transport::with_commands_locked(|commands| commands.detach()) };
    unsafe { coffee_uart_lock_state(false) };
    result
}

#[unsafe(no_mangle)]
extern "C" fn coffee_machine_attach(id: &Id, expected: &Id) -> u8 {
    crate::client::workspace::attach(id, expected)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_machine_detach() -> bool {
    crate::client::workspace::detach()
}
