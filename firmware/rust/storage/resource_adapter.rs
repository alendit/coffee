//! The queue moves PSRAM allocations, never a borrowed VM string. The
//! worker is the sole file client. All FILE pointers close on every exit.
use super::resources::{self, Pool, ROW_BYTES};
use crate::snapshots::DataPlaneStatus;
use core::{
    cell::UnsafeCell,
    ffi::{CStr, c_char, c_long, c_void},
    mem::ManuallyDrop,
    ptr::NonNull,
    slice,
};

type Handle = NonNull<c_void>;
unsafe extern "C" {
    fn coffee_slot_alloc(len: u32) -> Option<NonNull<u8>>;
    fn coffee_slot_free(block: NonNull<u8>);
    fn coffee_slot_lock(enter: bool);
    fn coffee_file_size(path: *const c_char, bytes: &mut u64) -> i32;
    fn coffee_file_open(
        path: *const c_char,
        mode: *const c_char,
        missing: &mut bool,
    ) -> Option<Handle>;
    fn coffee_file_remove(path: *const c_char) -> i32;
    fn coffee_file_seek(file: Handle, offset: c_long, end: bool) -> bool;
    fn ftell(file: Handle) -> c_long;
    fn fgetc(file: Handle) -> i32;
    fn fputc(byte: i32, file: Handle) -> i32;
    fn fwrite(ptr: *const u8, size: usize, n: usize, file: Handle) -> usize;
    fn fflush(file: Handle) -> i32;
    fn fileno(file: Handle) -> i32;
    fn fsync(fd: i32) -> i32;
    fn fclose(file: Handle) -> i32;
    fn rename(old: *const c_char, new: *const c_char) -> i32;

    #[cfg(not(target_arch = "xtensa"))]
    fn coffee_host_resource_path(path: *const c_char) -> *const c_char;
}

struct Shared(UnsafeCell<Pool>);
// SAFETY: all access is under the data-plane lock. No reference into
// the pool survives unlocking. Row contents belong to their holder.
unsafe impl Sync for Shared {}
static SHARED: Shared = Shared(UnsafeCell::new(Pool::EMPTY));

#[inline(always)]
pub(super) fn locked<T>(f: impl FnOnce(&mut Pool) -> T) -> T {
    unsafe {
        coffee_slot_lock(true);
        let value = f(&mut *SHARED.0.get());
        coffee_slot_lock(false);
        value
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_resource_snapshot_locked(out: &mut DataPlaneStatus) {
    // The status binding already holds s_lock and initialized its output.
    unsafe { &*SHARED.0.get() }.snapshot(out);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_resource_submit(data: *const u8, length: usize) -> u8 {
    if data.is_null() || length > isize::MAX as usize {
        return 2;
    }
    // The binding holds the VM object for the duration of this call.
    let bytes = unsafe { slice::from_raw_parts(data, length) };
    resources::submit(bytes)
}

pub(super) struct Row {
    block: NonNull<u8>,
    len: usize,
}
impl Row {
    pub(super) fn allocate() -> Option<Self> {
        unsafe { coffee_slot_alloc(ROW_BYTES as u32) }.map(|block| Self { block, len: 0 })
    }
    pub(super) fn free(self) {
        unsafe { coffee_slot_free(self.block) }
    }
    pub(super) fn copy(&mut self, data: &[u8]) {
        let n = data.len().min(ROW_BYTES);
        // Only a checked-out row can be written. Its initialized prefix
        // is the only memory a downstream consumer is allowed to see.
        unsafe {
            self.block
                .as_ptr()
                .copy_from_nonoverlapping(data.as_ptr(), n)
        };
        self.len = n;
    }
    pub(super) fn bytes(&self) -> &[u8] {
        unsafe { slice::from_raw_parts(self.block.as_ptr(), self.len) }
    }
}

#[inline(always)]
fn path(name: &'static CStr) -> *const c_char {
    #[cfg(target_arch = "xtensa")]
    {
        name.as_ptr()
    }
    #[cfg(not(target_arch = "xtensa"))]
    unsafe {
        coffee_host_resource_path(name.as_ptr())
    }
}

pub(super) struct File(Handle);
impl File {
    pub(super) fn open(name: &'static CStr, mode: &CStr) -> Result<Option<Self>, ()> {
        let mut missing = false;
        match unsafe { coffee_file_open(path(name), mode.as_ptr(), &mut missing) } {
            Some(file) => Ok(Some(Self(file))),
            None if missing => Ok(None),
            None => Err(()),
        }
    }
    pub(super) fn seek_end(&mut self) -> bool {
        unsafe { coffee_file_seek(self.0, 0, true) }
    }
    pub(super) fn seek(&mut self, offset: c_long) -> bool {
        unsafe { coffee_file_seek(self.0, offset, false) }
    }
    pub(super) fn position(&self) -> Option<c_long> {
        let n = unsafe { ftell(self.0) };
        (n >= 0).then_some(n)
    }
    pub(super) fn read_byte(&mut self) -> Option<u8> {
        u8::try_from(unsafe { fgetc(self.0) }).ok()
    }
    pub(super) fn newline(&mut self) -> bool {
        unsafe { fputc(b'\n' as i32, self.0) >= 0 }
    }
    pub(super) fn write(&mut self, line: &[u8]) -> bool {
        unsafe { fwrite(line.as_ptr(), 1, line.len(), self.0) == line.len() }
    }
    pub(super) fn flush(&self) -> bool {
        unsafe { fflush(self.0) == 0 }
    }
    pub(super) fn sync(&self) -> bool {
        let fd = unsafe { fileno(self.0) };
        fd < 0 || unsafe { fsync(fd) == 0 }
    }
    pub(super) fn close(self) -> bool {
        let file = ManuallyDrop::new(self);
        unsafe { fclose(file.0) == 0 }
    }
    #[inline(never)]
    pub(super) fn size(name: &'static CStr) -> Option<u64> {
        let mut n = 0;
        match unsafe { coffee_file_size(path(name), &mut n) } {
            0 => Some(0),
            1 => Some(n),
            _ => None,
        }
    }
    pub(super) fn remove(name: &'static CStr) -> bool {
        unsafe { coffee_file_remove(path(name)) >= 0 }
    }
    pub(super) fn rename(from: &'static CStr, to: &'static CStr) -> bool {
        unsafe { rename(path(from), path(to)) == 0 }
    }
}
impl Drop for File {
    fn drop(&mut self) {
        unsafe {
            fclose(self.0);
        }
    }
}
