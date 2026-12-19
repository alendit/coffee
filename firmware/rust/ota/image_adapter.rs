//! Synchronous FILE and mbedTLS calls. Each live digest exclusively
//! borrows its own aligned context until cleanup, including failed starts.
#[cfg(not(target_arch = "xtensa"))]
use super::{image, record::read_id};
use core::{
    ffi::{CStr, c_char, c_void},
    mem::{ManuallyDrop, MaybeUninit},
    ptr::NonNull,
};

type Handle = NonNull<c_void>;
unsafe extern "C" {
    fn coffee_image_stat(path: *const c_char) -> u32;
    fn coffee_image_open(path: *const c_char) -> Option<Handle>;
    fn coffee_image_read(file: Handle, out: *mut u8, len: usize) -> usize;
    fn coffee_image_close(file: Handle) -> bool;
    fn coffee_image_hash_start(ctx: &mut Context) -> bool;
    fn coffee_image_hash_update(ctx: &mut Context, bytes: *const u8, len: usize) -> bool;
    fn coffee_image_hash_end(ctx: &mut Context, digest: &mut [u8; 32]) -> bool;
    fn coffee_image_hash_free(ctx: &mut Context);
    safe fn coffee_recovery_yield_image();
}

pub(super) fn yield_image() {
    coffee_recovery_yield_image()
}

pub(super) struct Path<'a>(&'a CStr);
impl<'a> Path<'a> {
    #[cfg(any(feature = "sd-host", target_arch = "xtensa"))]
    pub(super) fn new(path: &'a super::path::Path) -> Self {
        // Fixed-size buffer with a permanent NUL in the last byte.
        Self(unsafe { CStr::from_ptr(path.bytes().as_ptr().cast()) })
    }
    pub(super) fn size(&self) -> u32 {
        unsafe { coffee_image_stat(self.0.as_ptr()) }
    }
    pub(super) fn open(self) -> Option<File> {
        unsafe { coffee_image_open(self.0.as_ptr()) }.map(File)
    }
}

pub(super) struct File(Handle);
impl File {
    pub(super) fn exact(&mut self, out: &mut [u8]) -> bool {
        unsafe { coffee_image_read(self.0, out.as_mut_ptr(), out.len()) == out.len() }
    }
    pub(super) fn read<'a>(&mut self, out: &'a mut [MaybeUninit<u8>]) -> Option<&'a [u8]> {
        let data = out.as_mut_ptr().cast();
        // fread initializes the whole prefix only on an exact read.
        if unsafe { coffee_image_read(self.0, data, out.len()) } != out.len() {
            return None;
        }
        Some(unsafe { core::slice::from_raw_parts(data, out.len()) })
    }
    pub(super) fn close(self) -> bool {
        let file = ManuallyDrop::new(self);
        unsafe { coffee_image_close(file.0) }
    }
}
impl Drop for File {
    fn drop(&mut self) {
        unsafe {
            coffee_image_close(self.0);
        }
    }
}

#[repr(C, align(8))]
pub(super) struct Context([MaybeUninit<u8>; 120]);
impl Context {
    pub(super) const fn new() -> Self {
        Self([MaybeUninit::uninit(); 120])
    }
    pub(super) fn start(&mut self) -> Option<Hash<'_>> {
        let ok = unsafe { coffee_image_hash_start(self) };
        ok.then_some(Hash(self))
    }
}
pub(super) struct Hash<'a>(&'a mut Context);
impl Hash<'_> {
    pub(super) fn update(&mut self, data: &[u8]) -> bool {
        unsafe { coffee_image_hash_update(self.0, data.as_ptr(), data.len()) }
    }
    pub(super) fn finish(self) -> Option<[u8; 32]> {
        let mut digest = [0; 32];
        unsafe { coffee_image_hash_end(self.0, &mut digest) }.then_some(digest)
    }
}
impl Drop for Hash<'_> {
    fn drop(&mut self) {
        unsafe { coffee_image_hash_free(self.0) }
    }
}

// Caller lends disjoint terminated strings, uninitialized scratch and
// optional failure output for this call. Only static messages escape.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_recovery_verify_image_file(
    path: *const c_char,
    size: u32,
    sha: *const u8,
    release: *const u8,
    scratch: *mut MaybeUninit<u8>,
    len: usize,
    failure: Option<&mut MaybeUninit<*const c_char>>,
) -> bool {
    let result = if path.is_null()
        || sha.is_null()
        || release.is_null()
        || scratch.is_null()
        || len == 0
        || len > isize::MAX as usize
    {
        Err(c"invalid verifier arguments")
    } else {
        unsafe {
            let mut checks = image::Checks::EMPTY;
            image::verify(
                Path(CStr::from_ptr(path)),
                size,
                read_id(sha),
                read_id(release),
                core::slice::from_raw_parts_mut(scratch, len),
                &mut checks,
            )
        }
    };
    if let Some(reason) = failure {
        reason.write(result.err().map_or(core::ptr::null(), CStr::as_ptr));
    }
    result.is_ok()
}
