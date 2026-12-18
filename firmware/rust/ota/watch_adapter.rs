use super::{
    record::{Id, read_hex},
    usb::{Authority, trial},
    watch::Watch,
};
use core::ffi::c_void;
static WATCH: Watch = Watch::new();

unsafe extern "C" {
    safe fn coffee_watch_io(op: u8, value: u32, limit: u32) -> u64;
}
#[inline(never)]
fn service(op: u8, value: u32, limit: u32) -> u64 {
    coffee_watch_io(op, value, limit)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_ota_watchdog_start() {
    WATCH.start(service)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_watch_task(_: *mut c_void) {
    WATCH.run(service)
}
unsafe extern "C" {
    fn coffee_usb_ota_poc_nvs_load(record: &mut Authority) -> i32;
    fn coffee_watch_running(pending: &mut bool) -> bool;
    safe fn coffee_watch_release() -> *const u8;
    fn coffee_panic_record_set_candidate_trial(
        digest: &Id,
        release: &Id,
        generation: u32,
        slot: u8,
    ) -> bool;
    safe fn coffee_watch_announce();
}
pub(super) fn load(memory: &mut Authority) -> bool {
    unsafe { coffee_usb_ota_poc_nvs_load(memory) == 1 }
}
pub(super) fn running() -> (bool, bool) {
    let mut pending = false;
    let main = unsafe { coffee_watch_running(&mut pending) };
    (main, pending)
}
pub(super) fn release() -> Option<&'static Id> {
    // The marker is embedded in the running image for its whole lifetime.
    unsafe { read_hex::<true>(coffee_watch_release()) }
}
pub(super) fn stamp(digest: &Id, release: &Id, generation: u32, slot: u8) -> bool {
    unsafe { coffee_panic_record_set_candidate_trial(digest, release, generation, slot) }
}
pub(super) fn announce() {
    coffee_watch_announce()
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_usb_ota_poc_test_hold_if_requested() {
    // The sole caller is app_main during startup. The independent watchdog
    // sees only the atomic trial latch, never this boot record.
    static mut MEMORY: Authority = Authority::EMPTY;
    let memory = &raw mut MEMORY;
    let (recorded, hold) = trial::inspect(unsafe { &mut *memory });
    WATCH.trial(recorded, hold, service);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_ota_watchdog_trial_active() -> bool {
    WATCH.active()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_watch_elapsed(now: u64) -> u64 {
    WATCH.elapsed(now)
}
