//! A file or directory is owned until close. The VFS copies the path
//! synchronously. Directory entry bytes expire on the next read.
use core::{
    ffi::{CStr, c_char, c_long, c_void},
    ptr::NonNull,
};
type Handle = NonNull<c_void>;
unsafe extern "C" {
    fn coffee_dir_open(path: *const c_char) -> Option<Handle>;
    fn coffee_dir_entry(dir: Handle) -> *const c_char;
    fn coffee_dir_close(dir: Handle);
    fn coffee_file_exists(path: *const c_char) -> bool;
    fn coffee_file_read(file: Handle, p: NonNull<u8>, n: usize, failed: &mut bool) -> usize;
    fn coffee_file_write(
        file: Handle,
        p: *const u8,
        n: usize,
        errno: &mut i32,
        failed: &mut bool,
    ) -> usize;
    fn coffee_file_size(path: *const c_char, bytes: &mut u64) -> i32;
    fn coffee_file_open(
        path: *const c_char,
        mode: *const c_char,
        missing: &mut bool,
    ) -> Option<Handle>;
    fn coffee_file_remove(path: *const c_char) -> i32;
    fn coffee_file_seek(file: Handle, offset: c_long, end: bool) -> bool;
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    fn ftell(file: Handle) -> c_long;
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    fn fgetc(file: Handle) -> i32;
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    fn fputc(byte: i32, file: Handle) -> i32;
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    fn fwrite(ptr: *const u8, size: usize, n: usize, file: Handle) -> usize;
    #[cfg_attr(not(target_arch = "xtensa"), link_name = "coffee_host_fflush")]
    fn fflush(file: Handle) -> i32;
    fn fileno(file: Handle) -> i32;
    #[cfg_attr(not(target_arch = "xtensa"), link_name = "coffee_host_fsync")]
    fn fsync(fd: i32) -> i32;
    fn fclose(file: Handle) -> i32;
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    fn rename(old: *const c_char, new: *const c_char) -> i32;

    #[cfg(not(target_arch = "xtensa"))]
    fn coffee_host_sd_path(path: *const c_char) -> *const c_char;
}
#[inline(always)]
fn path(name: &CStr) -> *const c_char {
    #[cfg(target_arch = "xtensa")]
    {
        name.as_ptr()
    }
    #[cfg(not(target_arch = "xtensa"))]
    unsafe {
        coffee_host_sd_path(name.as_ptr())
    }
}

pub(super) struct File(Handle);
impl File {
    pub(super) fn open(name: &CStr, mode: &CStr) -> Result<Option<Self>, ()> {
        let mut missing = false;
        match unsafe { coffee_file_open(path(name), mode.as_ptr(), &mut missing) } {
            Some(file) => Ok(Some(Self(file))),
            None if missing => Ok(None),
            None => Err(()),
        }
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn seek_end(&mut self) -> bool {
        unsafe { coffee_file_seek(self.0, 0, true) }
    }
    pub(super) fn seek(&mut self, offset: c_long) -> bool {
        unsafe { coffee_file_seek(self.0, offset, false) }
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn position(&self) -> Option<c_long> {
        let n = unsafe { ftell(self.0) };
        (n >= 0).then_some(n)
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn read_byte(&mut self) -> Option<u8> {
        u8::try_from(unsafe { fgetc(self.0) }).ok()
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn newline(&mut self) -> bool {
        unsafe { fputc(b'\n' as i32, self.0) >= 0 }
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn write(&mut self, line: &[u8]) -> bool {
        unsafe { fwrite(line.as_ptr(), 1, line.len(), self.0) == line.len() }
    }
    pub(super) fn flush(&self) -> bool {
        unsafe { fflush(self.0) == 0 }
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn sync(&self) -> bool {
        let fd = unsafe { fileno(self.0) };
        fd < 0 || unsafe { fsync(fd) == 0 }
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn close(self) -> bool {
        let file = core::mem::ManuallyDrop::new(self);
        unsafe { fclose(file.0) == 0 }
    }
    #[inline(never)]
    pub(super) fn stat(name: &CStr) -> Result<Option<u64>, ()> {
        let mut n = 0;
        match unsafe { coffee_file_size(path(name), &mut n) } {
            0 => Ok(None),
            1 => Ok(Some(n)),
            _ => Err(()),
        }
    }
    pub(super) fn exists(name: &CStr) -> bool {
        unsafe { coffee_file_exists(path(name)) }
    }
    pub(super) fn remove(name: &CStr) -> i32 {
        unsafe { coffee_file_remove(path(name)) }
    }
    pub(super) fn durable(&self) -> bool {
        let fd = unsafe { fileno(self.0) };
        fd >= 0 && unsafe { fsync(fd) == 0 }
    }
    pub(super) fn append(&mut self, line: &[u8]) -> Result<(), (usize, i32, bool)> {
        let mut errno = 0;
        let mut failed = false;
        let n = unsafe {
            coffee_file_write(self.0, line.as_ptr(), line.len(), &mut errno, &mut failed)
        };
        if n == line.len() {
            Ok(())
        } else {
            Err((n, errno, failed))
        }
    }
    pub(super) fn read(
        &mut self,
        capacity: usize,
    ) -> Result<Option<crate::job_adapter::Block>, &'static CStr> {
        use crate::job_adapter::payload;
        if capacity == 0 {
            return Ok(None);
        }
        let mut failed = false;
        let data = payload::allocate(capacity).ok_or(c"log result PSRAM unavailable")?;
        // SAFETY: data is the freshly allocated, exclusive destination.
        // fread initializes only its returned prefix. The block remains
        // private until the file has been closed and its receipt accepted.
        let n = unsafe { coffee_file_read(self.0, data, capacity, &mut failed) };
        let block = unsafe { payload::initialized(data, n.min(capacity)) };
        if failed || n == 0 {
            payload::release(Some(block));
            return if failed {
                Err(c"log range read failed")
            } else {
                Ok(None)
            };
        }
        Ok(Some(block))
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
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

pub(super) struct Directory(Handle);
impl Directory {
    pub(super) fn open(name: &CStr) -> Option<Self> {
        unsafe { coffee_dir_open(path(name)) }.map(Self)
    }
    pub(super) fn next(&mut self) -> Option<&[u8]> {
        let ptr = unsafe { coffee_dir_entry(self.0) };
        if ptr.is_null() {
            None
        } else {
            Some(unsafe { CStr::from_ptr(ptr) }.to_bytes())
        }
    }
}
impl Drop for Directory {
    fn drop(&mut self) {
        unsafe { coffee_dir_close(self.0) }
    }
}
