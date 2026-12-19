//! Boot-only IDF bindings. The entry runs on mp_task before the VM starts.
//! Each operation installs or reuses one permanent handle.
unsafe extern "C" {
    fn coffee_uart_core_storage() -> bool;
    fn coffee_uart_events() -> bool;
    fn coffee_uart_control_lock() -> bool;
    fn coffee_uart_tx_lock(port: u32) -> bool;
    fn coffee_uart_claim() -> bool;
    fn coffee_uart_release();
    fn coffee_uart_spawn() -> bool;
}

#[unsafe(no_mangle)]
extern "C" fn coffee_uart_boot(profile_ready: bool) {
    super::startup::boot::start(profile_ready);
}

pub(super) fn core_storage() -> bool {
    unsafe { coffee_uart_core_storage() }
}
pub(super) fn events() -> bool {
    unsafe { coffee_uart_events() }
}
pub(super) fn control_lock() -> bool {
    unsafe { coffee_uart_control_lock() }
}
pub(super) fn tx_lock(port: u32) -> bool {
    unsafe { coffee_uart_tx_lock(port) }
}
pub(super) fn claim() -> bool {
    unsafe { coffee_uart_claim() }
}
pub(super) fn release() {
    unsafe { coffee_uart_release() }
}
pub(super) fn spawn() -> bool {
    unsafe { coffee_uart_spawn() }
}
