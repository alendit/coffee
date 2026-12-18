//! app_main enters at most once. All file and partition operations
//! borrow memory synchronously. An unfinished OTA writer aborts on drop.
use super::{
    record::Record,
    sd::{self, Block, Workspace},
};
use core::{
    ffi::CStr,
    mem::{ManuallyDrop, MaybeUninit},
};

unsafe extern "C" {
    safe fn coffee_sd_directory() -> bool;
    fn coffee_sd_load(slots: &mut MaybeUninit<[Record; 2]>) -> i32;
    fn coffee_sd_loaded(record: &Record);
    fn coffee_sd_persist(slot: u8, record: &Record) -> bool;
    safe fn coffee_sd_state() -> i32;
    safe fn coffee_sd_verified_size() -> u32;
    fn coffee_sd_read(offset: u32, bytes: *mut u8, len: u32) -> bool;
    fn coffee_sd_begin(size: u32, handle: &mut u32) -> bool;
    fn coffee_sd_write(handle: u32, bytes: *const u8, len: u32) -> bool;
    fn coffee_sd_abort(handle: u32);
    fn coffee_sd_end(handle: u32) -> bool;
    safe fn coffee_recover_select() -> bool;
}

pub(super) fn directory() -> bool {
    coffee_sd_directory()
}
pub(super) fn load(slots: &mut MaybeUninit<[Record; 2]>) -> Option<(u8, &mut [Record; 2])> {
    // The detailed reader initializes both wire records and validates
    // length, CRC, phase and generation before returning the selected slot.
    match unsafe { coffee_sd_load(slots) } {
        index @ (0 | 1) => Some((index as u8, unsafe { slots.assume_init_mut() })),
        _ => None,
    }
}
pub(super) fn loaded(r: &Record) {
    unsafe { coffee_sd_loaded(r) }
}
pub(super) fn persist(slot: u8, r: &Record) -> bool {
    unsafe { coffee_sd_persist(slot, r) }
}
pub(super) fn state() -> i32 {
    coffee_sd_state()
}
pub(super) fn verified_size() -> u32 {
    coffee_sd_verified_size()
}
pub(super) fn select() -> bool {
    coffee_recover_select()
}
pub(super) fn read(offset: u32, remaining: u32, block: &mut Block) -> Option<&[u8]> {
    let count = remaining.min(block.len() as u32);
    let dst = block.as_mut_ptr().cast();
    if count == 0 || !unsafe { coffee_sd_read(offset, dst, count) } {
        return None;
    }
    Some(unsafe { core::slice::from_raw_parts(dst, count as usize) })
}

pub(super) struct Writer(u32);
impl Writer {
    pub(super) fn begin(size: u32) -> Option<Self> {
        let mut handle = 0;
        if !unsafe { coffee_sd_begin(size, &mut handle) } {
            return None;
        }
        Some(Self(handle))
    }
    pub(super) fn write(&mut self, bytes: &[u8]) -> bool {
        unsafe { coffee_sd_write(self.0, bytes.as_ptr(), bytes.len() as u32) }
    }
    pub(super) fn end(self) -> bool {
        // esp_ota_end consumes the handle even on a validation error.
        let writer = ManuallyDrop::new(self);
        unsafe { coffee_sd_end(writer.0) }
    }
}
impl Drop for Writer {
    fn drop(&mut self) {
        unsafe { coffee_sd_abort(self.0) }
    }
}

// Exclusive entry from the single recovery main task. The static records,
// path and hash workspaces stay out of the flash driver's call chain.
#[cfg_attr(target_arch = "xtensa", unsafe(export_name = "coffee_recover_sd"))]
#[inline(never)]
pub(super) fn execute(
    report: &mut super::report::Report,
    work: &mut Workspace,
    block: &mut Block,
    slots: &mut MaybeUninit<[Record; 2]>,
) -> Result<sd::Receipt, &'static CStr> {
    sd::run(report, work, block, slots)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_recover_sd(
    block: &mut Block,
    error: &mut i32,
    detail: &mut *const core::ffi::c_char,
) -> i32 {
    static mut WORK: Workspace = Workspace::EMPTY;
    static mut RECORDS: MaybeUninit<[Record; 2]> = MaybeUninit::uninit();
    let work = &raw mut WORK;
    let records = &raw mut RECORDS;
    let result = unsafe {
        execute(
            &mut super::report::Report::new(None),
            &mut *work,
            block,
            &mut *records,
        )
    };
    *error = 0;
    match result {
        Err(why) => {
            *detail = why.as_ptr();
            -2
        }
        Ok(receipt) => {
            *detail = receipt.detail.map_or(core::ptr::null(), CStr::as_ptr);
            if receipt.code < 0 {
                *error = -receipt.code;
                -1
            } else {
                receipt.code
            }
        }
    }
}
