use super::{
    record::{Id, read_hex},
    usb::{Authority, trial},
    watch::Watch,
};
use core::ffi::c_void;
static WATCH: Watch = Watch::new();

// Separate operations prevent a hold or delay from acquiring the
// authority to reset the board. Leave the logger before entering IDF
// shutdown, including when stdout is unbuffered.
unsafe extern "C" {
    safe fn coffee_watch_clock() -> u64;
    safe fn coffee_watch_spawn() -> bool;
    safe fn coffee_watch_wait(ms: u32);
    safe fn coffee_watch_delete();
    safe fn coffee_watch_refused();
    safe fn coffee_watch_expired();
    safe fn coffee_panic_record_boot_timeout(elapsed: u32, limit: u32) -> bool;
    safe fn esp_restart();
}

pub(super) fn clock() -> u64 {
    coffee_watch_clock()
}
pub(super) fn spawn() -> bool {
    coffee_watch_spawn()
}
pub(super) fn wait(ms: u32) {
    coffee_watch_wait(ms);
}
pub(super) fn finish() {
    coffee_watch_delete();
}
pub(super) fn refused() {
    coffee_watch_refused();
}
pub(super) fn expired() {
    coffee_watch_expired();
}
pub(super) fn record(elapsed: u32, limit: u32) {
    coffee_panic_record_boot_timeout(elapsed, limit);
}
#[inline(always)]
pub(super) fn restart() {
    esp_restart();
}

#[unsafe(no_mangle)]
extern "C" fn coffee_ota_watchdog_start() {
    WATCH.start()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_watch_task(_: *mut c_void) {
    WATCH.run()
}
unsafe extern "C" {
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
    WATCH.trial(recorded, hold);
}
#[unsafe(no_mangle)]
extern "C" fn coffee_ota_watchdog_trial_active() -> bool {
    WATCH.active()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_watch_elapsed(now: u64) -> u64 {
    WATCH.elapsed(now)
}
