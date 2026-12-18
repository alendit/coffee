//! Single storage task, platform handles and synchronous loans.
//! The network prefix is immutable until the batch settles. USB owns
//! the block between receipts, so the worker never retains a slice of it.
use super::{Buffer, Update};
use crate::ota::{
    stream_adapter as stream,
    usb::{Authority, receive::BLOCK, worker::Worker},
};
use crate::snapshots::UpdateRequest as Request;
use core::{
    cell::UnsafeCell,
    ffi::{CStr, c_char, c_void},
    mem::MaybeUninit,
    ptr::{self, NonNull},
};

type Handle = NonNull<c_void>;
unsafe extern "C" {
    fn coffee_slot_lock(enter: bool);
    safe fn coffee_slot_clock() -> u64;
    fn coffee_slot_storage(reserve: bool) -> bool;
    fn coffee_slot_current(out: &mut MaybeUninit<Authority>) -> bool;
    fn coffee_slot_publish(record: &Authority);
    fn coffee_usb_ota_poc_nvs_persist(record: &Authority) -> bool;
    fn coffee_slot_free(block: NonNull<u8>);
    fn coffee_slot_remove(target: u8);
    fn coffee_slot_open(target: u8) -> Option<Handle>;
    fn coffee_slot_unbuffered(file: Handle) -> bool;
    fn coffee_slot_write(file: Handle, data: NonNull<u8>, len: u32) -> bool;
    fn coffee_slot_close(file: Handle) -> bool;
    fn coffee_slot_sync(file: Handle) -> bool;
    fn coffee_slot_hash_begin() -> bool;
    fn coffee_slot_hash_update(data: NonNull<u8>, len: u32) -> bool;
    fn coffee_slot_hash_end(out: &mut [u8; 32]) -> bool;
    fn coffee_slot_hash_free();
    fn coffee_slot_job(job: u32, state: u8, message: *const c_char);
    fn coffee_slot_receiving();
    fn coffee_slot_prefix() -> *const u8;
}

pub(in crate::ota) fn locked<T>(f: impl FnOnce(&mut Update) -> T) -> T {
    // All callers are infallible bounded state changes in the storage worker.
    // No calls to the driver or callback into the owner are made in f.
    unsafe {
        coffee_slot_lock(true);
        let result = super::locked(f);
        coffee_slot_lock(false);
        result
    }
}
pub(in crate::ota) fn clock() -> u64 {
    coffee_slot_clock()
}
pub(in crate::ota) fn publish_job(job: u32, state: u8, error: Option<&'static CStr>) {
    unsafe { coffee_slot_job(job, state, error.map_or(ptr::null(), CStr::as_ptr)) }
}
// The existing storage arena is exclusive to this turn. Never borrow
// uninitialized bytes as an Authority, even on a failed lookup.
#[repr(transparent)]
pub(in crate::ota) struct Scratch(MaybeUninit<Authority>);
impl Scratch {
    pub(in crate::ota) fn current(&mut self) -> Option<&mut Authority> {
        unsafe { coffee_slot_current(&mut self.0).then(|| self.0.assume_init_mut()) }
    }
}
pub(in crate::ota) fn persist(record: &Authority) -> bool {
    unsafe { coffee_usb_ota_poc_nvs_persist(record) }
}
pub(in crate::ota) fn publish(record: &Authority) {
    unsafe { coffee_slot_publish(record) }
}
pub(in crate::ota) fn remove(slot: u8) {
    unsafe { coffee_slot_remove(slot) }
}
pub(in crate::ota) fn receiving() {
    unsafe { coffee_slot_receiving() }
}

pub(in crate::ota) struct Storage(());
impl Storage {
    pub(in crate::ota) fn reserve() -> Option<Self> {
        unsafe { coffee_slot_storage(true) }.then(|| Self(()))
    }
}
impl Drop for Storage {
    fn drop(&mut self) {
        unsafe {
            coffee_slot_storage(false);
        }
    }
}

pub(in crate::ota) struct Block(NonNull<u8>);
impl Block {
    pub(in crate::ota) fn own(block: Buffer) -> Self {
        Self(block.0)
    }
    pub(in crate::ota) fn copy(&mut self, bytes: &[u8]) {
        if bytes.len() <= BLOCK as usize {
            // The held socket block and the slot allocation are distinct.
            unsafe {
                ptr::copy_nonoverlapping(bytes.as_ptr(), self.0.as_ptr(), bytes.len());
            }
        }
    }
}
impl Drop for Block {
    fn drop(&mut self) {
        unsafe { coffee_slot_free(self.0) }
    }
}

pub(in crate::ota) struct File(Handle);
impl File {
    pub(in crate::ota) fn open(target: u8) -> Option<Self> {
        unsafe { coffee_slot_open(target) }.map(Self)
    }
    pub(in crate::ota) fn unbuffered(&mut self) -> bool {
        unsafe { coffee_slot_unbuffered(self.0) }
    }
    pub(in crate::ota) fn write(&mut self, block: &Block, len: u32) -> bool {
        len <= BLOCK && unsafe { coffee_slot_write(self.0, block.0, len) }
    }
    pub(in crate::ota) fn sync(&mut self) -> bool {
        unsafe { coffee_slot_sync(self.0) }
    }
    pub(in crate::ota) fn close(self) -> bool {
        let file = core::mem::ManuallyDrop::new(self);
        unsafe { coffee_slot_close(file.0) }
    }
}
impl Drop for File {
    fn drop(&mut self) {
        unsafe {
            coffee_slot_close(self.0);
        }
    }
}

pub(in crate::ota) struct Hash(());
impl Hash {
    pub(in crate::ota) fn begin() -> Option<Self> {
        let guard = Self(());
        unsafe { coffee_slot_hash_begin() }.then_some(guard)
    }
    pub(in crate::ota) fn update(&mut self, block: &Block, len: u32) -> bool {
        len <= BLOCK && unsafe { coffee_slot_hash_update(block.0, len) }
    }
    pub(in crate::ota) fn finish(self) -> Option<[u8; 32]> {
        let mut digest = [0; 32];
        unsafe { coffee_slot_hash_end(&mut digest) }.then_some(digest)
    }
}
impl Drop for Hash {
    fn drop(&mut self) {
        unsafe { coffee_slot_hash_free() }
    }
}

pub(in crate::ota) struct Body(());
impl Body {
    pub(in crate::ota) fn start(req: &Request) -> Option<Self> {
        let n = usize::from(req.prefix_length);
        if n > 512 {
            return None;
        }
        unsafe {
            stream::coffee_network_stream_start(req.socket_fd, coffee_slot_prefix(), n, req.length)
        }
        .then_some(Self(()))
    }
    pub(in crate::ota) fn next(&mut self) -> Option<&[u8]> {
        let mut data = ptr::null();
        let mut count = 0;
        // Only this consumer can release a held block. A second mutable
        // borrow of Body is impossible until the returned slice expires.
        unsafe {
            stream::coffee_network_stream_next(&mut data, &mut count)
                .then(|| core::slice::from_raw_parts(data, count))
        }
    }
    pub(in crate::ota) fn release(&mut self) {
        stream::coffee_network_stream_release()
    }
    pub(in crate::ota) fn finish(self) -> Option<&'static CStr> {
        stream::finish()
    }
}

struct Single(UnsafeCell<Worker>);
// SAFETY: this entry is non-reentrant and called only by storage_service.
// No command producer or workspace caller can access this state.
unsafe impl Sync for Single {}
static WORKER: Single = Single(UnsafeCell::new(Worker::EMPTY));
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_execute(
    req: &Request,
    mounted: bool,
    scratch: &mut Scratch,
) -> bool {
    unsafe { &mut *WORKER.0.get() }.run(req, mounted, scratch)
}
