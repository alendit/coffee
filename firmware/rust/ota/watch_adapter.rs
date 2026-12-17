use super::watch::Watch;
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
#[unsafe(no_mangle)]
extern "C" fn coffee_watch_trial(recorded: bool) {
    WATCH.trial(recorded)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_ota_watchdog_trial_active() -> bool {
    WATCH.active()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_watch_elapsed(now: u64) -> u64 {
    WATCH.elapsed(now)
}
