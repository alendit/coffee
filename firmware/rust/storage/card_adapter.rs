//! The SDSPI and VFS driver handles never enter the workspace or a queue.
use core::{
    ffi::{CStr, c_char, c_void},
    ptr::NonNull,
};
type Handle = NonNull<c_void>;

unsafe extern "C" {
    fn coffee_sd_bus(in_use: &mut bool) -> i32;
    fn coffee_sd_mount(card: &mut Option<Handle>) -> i32;
    fn coffee_sd_info(errno: &mut i32) -> i32;
    fn sdmmc_get_status(card: Handle) -> i32;
    fn esp_vfs_fat_sdcard_unmount(path: *const c_char, card: Handle) -> i32;
    fn coffee_sd_failure(stage: *const c_char, result: i32, errno: i32, status: i32);
    fn coffee_sd_error(error: *const c_char);
    #[link_name = "coffee_sd_bus_error"]
    pub(super) safe fn bus_error(error: i32);
    #[link_name = "coffee_sd_logs"]
    pub(super) safe fn log_directory() -> bool;
    #[link_name = "coffee_sd_ready"]
    pub(super) safe fn ready();
    #[link_name = "coffee_log_refresh"]
    pub(super) safe fn refresh();
    #[link_name = "coffee_log_bytes"]
    pub(super) safe fn log_bytes() -> u64;
    #[link_name = "coffee_log_prune"]
    pub(super) safe fn prune() -> bool;
    #[link_name = "coffee_log_open"]
    pub(super) safe fn open_log() -> bool;
}

pub(super) fn failure(stage: &'static CStr, code: i32, errno: i32, status: i32) {
    unsafe { coffee_sd_failure(stage.as_ptr(), code, errno, status) }
}
pub(super) fn error(message: &CStr) {
    unsafe { coffee_sd_error(message.as_ptr()) }
}

pub(super) enum Bus {
    New,
    InUse,
    Failed(i32),
}
pub(super) fn bus() -> Bus {
    let mut in_use = false;
    match unsafe { coffee_sd_bus(&mut in_use) } {
        0 => Bus::New,
        _ if in_use => Bus::InUse,
        code => Bus::Failed(code),
    }
}

// One successful mount produces exactly one handle. The owner retains
// it for task lifetime or consumes it to unwind a failed volume probe.
pub(super) struct Card(Handle);
impl Card {
    #[inline(always)]
    pub(super) fn mount() -> Result<Self, i32> {
        let mut card = None;
        match unsafe { coffee_sd_mount(&mut card) } {
            0 => card.map(Card).ok_or(-1),
            code => Err(code),
        }
    }
    pub(super) fn probe(&self) -> Result<(), (i32, i32)> {
        let mut errno = 0;
        match unsafe { coffee_sd_info(&mut errno) } {
            0 => Ok(()),
            code => Err((code, errno)),
        }
    }
    pub(super) fn status(&self) -> i32 {
        unsafe { sdmmc_get_status(self.0) }
    }
    pub(super) fn release(self) {
        unsafe {
            esp_vfs_fat_sdcard_unmount(c"/sd".as_ptr(), self.0);
        }
    }
}
