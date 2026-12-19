//! A file cannot escape a journal operation. Every record is a packed
//! byte array with alignment one. Drivers borrow it only for the I/O call.
use super::record::Record;
use core::{
    ffi::{CStr, c_char, c_void},
    mem::ManuallyDrop,
    ptr::NonNull,
};
type Handle = NonNull<c_void>;
unsafe extern "C" {
    fn coffee_journal_open(
        path: *const c_char,
        write: bool,
        error: &mut i32,
        missing: &mut bool,
    ) -> Option<Handle>;
    fn coffee_journal_read(
        file: Handle,
        out: &mut Record,
        size: u32,
        err: &mut i32,
        failed: &mut bool,
    ) -> u32;
    fn coffee_journal_tail(file: Handle, err: &mut i32) -> i32;
    fn coffee_journal_write(file: Handle, record: &Record, len: u32) -> i32;
    fn coffee_journal_flush(file: Handle) -> i32;
    fn coffee_journal_sync(file: Handle) -> i32;
    fn coffee_journal_close(file: Handle, err: &mut i32) -> bool;
}
fn status(code: i32) -> Result<(), i32> {
    if code == 0 { Ok(()) } else { Err(code) }
}
pub(super) struct File(Handle);
impl File {
    pub(super) fn open(path: &CStr, write: bool) -> Result<Self, (i32, bool)> {
        let (mut error, mut missing) = (0, false);
        let file = unsafe { coffee_journal_open(path.as_ptr(), write, &mut error, &mut missing) };
        file.map(Self).ok_or((error, missing))
    }
    pub(super) fn read(&mut self, out: &mut Record) -> (u32, Option<i32>) {
        let (mut err, mut failed) = (0, false);
        let bytes = unsafe {
            coffee_journal_read(
                self.0,
                out,
                size_of::<Record>() as u32,
                &mut err,
                &mut failed,
            )
        };
        (bytes, failed.then_some(err))
    }
    pub(super) fn trailing(&mut self) -> Result<bool, i32> {
        let mut err = 0;
        match unsafe { coffee_journal_tail(self.0, &mut err) } {
            0 => Ok(false),
            1 => Ok(true),
            _ => Err(err),
        }
    }
    pub(super) fn write(&mut self, record: &Record) -> Result<(), i32> {
        status(unsafe { coffee_journal_write(self.0, record, size_of::<Record>() as u32) })
    }
    pub(super) fn flush(&mut self) -> Result<(), i32> {
        status(unsafe { coffee_journal_flush(self.0) })
    }
    pub(super) fn sync(&mut self) -> Result<(), i32> {
        status(unsafe { coffee_journal_sync(self.0) })
    }
    pub(super) fn close(self) -> Result<(), i32> {
        let file = ManuallyDrop::new(self);
        let mut err = 0;
        if unsafe { coffee_journal_close(file.0, &mut err) } {
            Ok(())
        } else {
            Err(err)
        }
    }
}
impl Drop for File {
    fn drop(&mut self) {
        unsafe {
            coffee_journal_close(self.0, &mut 0);
        }
    }
}

// Only the host file witnesses require this layout. No record or
// selection receipt crosses the device boundary.
#[cfg(not(target_arch = "xtensa"))]
mod witness {
    use super::super::media::{self, Diagnostic};
    use super::*;
    use core::mem::MaybeUninit;
    const _: () = assert!(size_of::<Diagnostic>() == 32);
    #[unsafe(no_mangle)]
    unsafe extern "C" fn coffee_ota_journal_load_detailed(
        first: *const c_char,
        second: *const c_char,
        slots: &mut MaybeUninit<[Record; 2]>,
        diag: &mut MaybeUninit<Diagnostic>,
    ) -> bool {
        let records = slots.write(unsafe { core::mem::zeroed() });
        let (a, b) = unsafe { (CStr::from_ptr(first), CStr::from_ptr(second)) };
        media::load(a, b, records, diag.write(Diagnostic::EMPTY)) != media::Active::Absent
    }
    #[unsafe(no_mangle)]
    unsafe extern "C" fn coffee_ota_journal_read(
        path: *const c_char,
        out: &mut MaybeUninit<Record>,
    ) -> bool {
        let dst = out.write(unsafe { core::mem::zeroed() });
        media::read(unsafe { CStr::from_ptr(path) }, dst).valid()
    }
    #[unsafe(no_mangle)]
    unsafe extern "C" fn coffee_ota_journal_write(path: *const c_char, record: &Record) -> bool {
        let mut check = unsafe { core::mem::zeroed() };
        media::write(unsafe { CStr::from_ptr(path) }, record, &mut check).is_ok()
    }
    #[unsafe(no_mangle)]
    unsafe extern "C" fn coffee_ota_journal_format_load_error(
        diagnostic: &Diagnostic,
        stack: u32,
        heap: u32,
        largest: u32,
        out: *mut u8,
        len: usize,
    ) -> usize {
        let bytes = unsafe { core::slice::from_raw_parts_mut(out, len) };
        diagnostic.describe([stack, heap, largest], bytes)
    }
}
