//! Single storage task, platform handles and synchronous loans.
//! The network prefix is immutable until the batch settles. USB owns
//! the block between receipts, so the worker never retains a slice of it.
use super::Loan;
pub(in crate::ota) use super::queue::{clock, locked, publish_job};
use crate::ota::usb::nvs;
use crate::ota::{
    journal::Journal,
    record::{Id, read_hex},
    staging::{Path, Paths},
    stream_adapter as stream,
    usb::{Authority, receive::BLOCK, worker::Worker},
};
use crate::snapshots::UpdateRequest as Request;
use core::{
    ffi::{CStr, c_char, c_void},
    mem::MaybeUninit,
    ptr::{self, NonNull},
};

type Handle = NonNull<c_void>;
unsafe extern "C" {
    fn coffee_slot_free(block: NonNull<u8>);
    fn coffee_slot_remove(target: u8);
    fn coffee_slot_open(target: u8) -> Option<Handle>;
    fn coffee_slot_unbuffered(file: Handle) -> bool;
    fn coffee_slot_write(file: Handle, data: *const u8, len: u32) -> bool;
    fn coffee_slot_close(file: Handle) -> bool;
    fn coffee_slot_sync(file: Handle) -> bool;
    fn coffee_slot_hash_begin() -> bool;
    fn coffee_slot_hash_update(data: *const u8, len: u32) -> bool;
    fn coffee_slot_hash_end(out: &mut [u8; 32]) -> bool;
    fn coffee_slot_hash_free();
    fn coffee_slot_main(state: &mut u8) -> Option<Handle>;
    safe fn coffee_slot_health() -> u64;
    safe fn coffee_slot_mark_valid() -> bool;
    fn coffee_slot_release_id() -> *const u8;
    safe fn coffee_stage_directory() -> bool;
    fn coffee_stage_size(path: *const u8, size: &mut u32) -> i32;
    fn coffee_stage_reader(path: *const u8) -> Option<Handle>;
    fn coffee_stage_read(file: Handle, data: NonNull<u8>, len: u32) -> i32;
    fn coffee_stage_open(path: *const u8) -> Option<Handle>;
    fn coffee_stage_discard(path: *const u8);
    fn coffee_stage_rename(src: *const u8, dest: *const u8) -> bool;
    fn coffee_stage_dma(size: u32) -> Option<NonNull<u8>>;
    fn coffee_slot_alloc(len: u32) -> Option<NonNull<u8>>;
    fn coffee_slot_read(partition: Handle, offset: u32, block: NonNull<u8>, len: u32) -> bool;
    fn coffee_slot_select_recovery() -> bool;
    fn coffee_slot_restart(delay_ms: u32);
    fn coffee_slot_yield();
    fn coffee_stage_metrics(out: &mut [u32; 3]);
    fn coffee_stage_panic(tx: &Id, release: &Id);
    #[cfg(not(any(feature = "machine-host", target_arch = "xtensa")))]
    safe fn coffee_stage_log(open: bool);
    safe fn coffee_stage_running() -> Option<Handle>;
    safe fn coffee_stage_layout() -> Option<Handle>;
    fn coffee_stage_verify(image: Handle, out: &mut [u32; 96]) -> u32;
    fn coffee_stage_state(image: Handle) -> u8;
    safe fn coffee_stage_wait(ms: u32);

}

// Each access initializes its union member before taking a reference.
// The mutable borrow excludes any other use of this storage-turn arena.
#[repr(C)]
pub(crate) union Scratch {
    record: MaybeUninit<Authority>,
    prefix: MaybeUninit<[u8; 512]>,
    paths: MaybeUninit<Paths>,
    journal: MaybeUninit<Journal>,
}
const _: () = {
    assert!(size_of::<Scratch>() <= 2048);
    assert!(align_of::<Scratch>() <= 4);
};
impl Scratch {
    pub(in crate::ota) fn journal(&mut self) -> &mut Journal {
        // All wire fields accept zero, including Status::Ok, Selection::Empty
        // and Active::Absent. No record is available until a successful load.
        unsafe {
            let record = self.journal.as_mut_ptr();
            record.write_bytes(0, 1);
            &mut *record
        }
    }
    pub(in crate::ota) fn paths(&mut self, req: &Request) -> Result<&Paths, &'static CStr> {
        unsafe { self.paths.write(Paths::EMPTY) }.fill(req)
    }
    pub(in crate::ota) fn clear(&mut self) -> &mut Authority {
        unsafe { self.record.write(Authority::EMPTY) }
    }
    pub(in crate::ota) fn current(&mut self) -> Option<&mut Authority> {
        locked(|s| {
            s.slots
                .present()
                .map(|record| unsafe { self.record.write(*record) })
        })
    }
}
pub(in crate::ota) fn persist(record: &Authority) -> bool {
    nvs::persist(record)
}
pub(in crate::ota) fn publish(record: &Authority) {
    locked(|s| s.slots.publish(record))
}
pub(in crate::ota) fn remove(slot: u8) {
    unsafe { coffee_slot_remove(slot) }
}
pub(in crate::ota) fn receiving() {
    crate::storage::health::operation(c"ota-poc-http-stream");
}

pub(in crate::ota) struct Storage(());
impl Storage {
    pub(in crate::ota) fn reserve() -> Option<Self> {
        locked(|s| !s.busy() && s.usb.reserve(true)).then(|| Self(()))
    }
}
impl Drop for Storage {
    fn drop(&mut self) {
        locked(|s| s.usb.reserve(false));
    }
}

// Only the submitting binding sees the address, and only on a successful
// begin receipt. Neither a loan nor a queued descriptor can free the block.
impl Loan {
    pub(super) fn address(&self) -> *mut u8 {
        self.0.as_ptr()
    }
}
pub(in crate::ota) struct Block(NonNull<u8>, u32);
pub(in crate::ota) const DMA: u32 = 4096;
impl Block {
    pub(in crate::ota) fn capacity(&self) -> u32 {
        self.1
    }
    pub(in crate::ota) fn dma() -> Option<Self> {
        unsafe { coffee_stage_dma(DMA) }.map(|handle| Self(handle, DMA))
    }
    pub(in crate::ota) fn receive() -> Option<Self> {
        Self::allocate(BLOCK)
    }
    pub(in crate::ota) fn loan(&self) -> Loan {
        Loan(self.0)
    }
    pub(in crate::ota) fn allocate(bytes: u32) -> Option<Self> {
        unsafe { coffee_slot_alloc(bytes) }.map(|handle| Self(handle, bytes))
    }
    pub(in crate::ota) fn copy(&mut self, bytes: &[u8]) {
        if bytes.len() <= self.1 as usize {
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
    pub(in crate::ota) fn reader(path: &Path) -> Option<Self> {
        unsafe { coffee_stage_reader(path.bytes().as_ptr()) }.map(Self)
    }
    pub(in crate::ota) fn read<'a>(&mut self, block: &'a mut Block) -> Option<&'a [u8]> {
        let count = unsafe { coffee_stage_read(self.0, block.0, block.1) };
        // fread initializes only this prefix. The block cannot be reused
        // or freed until the scanner and hash finish with the returned slice.
        (count >= 0 && count as u32 <= block.1)
            .then(|| unsafe { core::slice::from_raw_parts(block.0.as_ptr(), count as usize) })
    }
    pub(in crate::ota) fn create(path: &Path) -> Option<Self> {
        unsafe { coffee_stage_open(path.bytes().as_ptr()) }.map(Self)
    }
    pub(in crate::ota) fn write_bytes(&mut self, data: &[u8]) -> bool {
        unsafe { coffee_slot_write(self.0, data.as_ptr(), data.len() as u32) }
    }
    pub(in crate::ota) fn open(target: u8) -> Option<Self> {
        unsafe { coffee_slot_open(target) }.map(Self)
    }
    pub(in crate::ota) fn unbuffered(&mut self) -> bool {
        unsafe { coffee_slot_unbuffered(self.0) }
    }
    pub(in crate::ota) fn write(&mut self, block: &Block, len: u32) -> bool {
        len <= block.1 && unsafe { coffee_slot_write(self.0, block.0.as_ptr(), len) }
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
    pub(in crate::ota) fn update_bytes(&mut self, data: &[u8]) -> bool {
        unsafe { coffee_slot_hash_update(data.as_ptr(), data.len() as u32) }
    }
    pub(in crate::ota) fn begin() -> Option<Self> {
        let guard = Self(());
        unsafe { coffee_slot_hash_begin() }.then_some(guard)
    }
    pub(in crate::ota) fn update(&mut self, block: &Block, len: u32) -> bool {
        len <= block.1 && unsafe { coffee_slot_hash_update(block.0.as_ptr(), len) }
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
    pub(in crate::ota) fn start(req: &Request, scratch: &mut Scratch) -> Option<Self> {
        let n = usize::from(req.prefix_length);
        if n > 512 {
            return None;
        }
        // Copy only the admitted prefix under the lock. The network
        // setup consumes this detached copy before the arena is reused.
        let data = unsafe { scratch.prefix.as_mut_ptr().cast::<u8>() };
        locked(|s| unsafe { ptr::copy_nonoverlapping(s.prefix().as_ptr(), data, n) });
        unsafe { stream::coffee_network_stream_start(req.socket_fd, data, n, req.length) }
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

// One storage allocation spans all turns of an upload. The producer
// only sees the queue. An empty receive leaves the writer untouched.
pub(crate) struct Consumer {
    writer: Worker,
    command: MaybeUninit<Request>,
}
const _: () = {
    assert!(size_of::<Consumer>() <= crate::ota::update::WORK_BYTES);
    assert!(align_of::<Consumer>() <= 8);
};
unsafe extern "C" {
    fn coffee_queue_take(command: &mut MaybeUninit<Request>) -> bool;
}
impl Consumer {
    // SAFETY: the aligned PSRAM slot has just been transferred to the
    // storage task. The descriptor needs no initialization until receive.
    pub(crate) unsafe fn init(slot: *mut Self) {
        unsafe { (&raw mut (*slot).writer).write(Worker::EMPTY) }
    }
}

// Keep a separate linked stack boundary for the complete update operation.
#[inline(never)]
#[unsafe(no_mangle)]
pub(crate) fn coffee_receive_execute(
    owner: &mut Consumer,
    mounted: bool,
    scratch: &mut Scratch,
    log: &mut Log,
) -> bool {
    if !unsafe { coffee_queue_take(&mut owner.command) } {
        return false;
    }
    // A successful receive copied one complete, typed queue item. The
    // writer cannot retain the command or borrow either workspace again.
    let req = unsafe { owner.command.assume_init_ref() };
    owner.writer.run(req, mounted, scratch, log);
    true
}

#[cfg(not(any(feature = "machine-host", target_arch = "xtensa")))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_test_update_init(slot: *mut Consumer) {
    unsafe { Consumer::init(slot) }
}
#[cfg(not(any(feature = "machine-host", target_arch = "xtensa")))]
#[unsafe(no_mangle)]
extern "C" fn coffee_test_update_turn(
    owner: &mut Consumer,
    mounted: bool,
    scratch: &mut Scratch,
) -> bool {
    coffee_receive_execute(owner, mounted, scratch, &mut Log)
}

#[derive(PartialEq, Eq, Copy, Clone)]
pub(in crate::ota) enum ImageState {
    Valid,
    Pending,
    Other,
}
pub(in crate::ota) struct Main(Handle);
impl Main {
    pub(in crate::ota) fn inspect() -> Result<(Self, ImageState), &'static CStr> {
        let mut code = 0;
        let handle = unsafe { coffee_slot_main(&mut code) }
            .ok_or(c"USB OTA POC confirmation requires ota_0")?;
        let state = match code {
            1 => ImageState::Valid,
            2 => ImageState::Pending,
            3 => ImageState::Other,
            _ => return Err(c"cannot inspect USB OTA POC boot state"),
        };
        Ok((Self(handle), state))
    }
    pub(in crate::ota) fn running() -> Option<Self> {
        let (image, state) = Self::inspect().ok()?;
        (state == ImageState::Valid).then_some(image)
    }
    pub(in crate::ota) fn confirmed(expected: &Id) -> Option<Self> {
        if identity() != Some(expected) {
            return None;
        }
        Self::running()
    }
    pub(in crate::ota) fn read(&self, data: &mut Block, offset: u32, len: u32) -> bool {
        len <= data.1 && unsafe { coffee_slot_read(self.0, offset, data.0, len) }
    }
}
pub(in crate::ota) fn identity() -> Option<&'static Id> {
    // The embedded payload string has static lifetime, unlike a VM ID.
    unsafe { read_hex::<true>(coffee_slot_release_id()) }
}
pub(in crate::ota) fn absent() -> bool {
    locked(|s| s.slots.absent())
}
// Path is constructed from a checked transaction ID and a fixed suffix.
// Its final byte is always NUL, and no driver retains its argument.
pub(in crate::ota) fn directory() -> bool {
    coffee_stage_directory()
}
pub(in crate::ota) fn size(path: &Path) -> Result<Option<u32>, ()> {
    let mut size = 0;
    match unsafe { coffee_stage_size(path.bytes().as_ptr(), &mut size) } {
        1 => Ok(Some(size)),
        0 => Ok(None),
        _ => Err(()),
    }
}
pub(in crate::ota) fn discard(path: &Path) {
    unsafe { coffee_stage_discard(path.bytes().as_ptr()) }
}
pub(in crate::ota) fn rename(src: &Path, dest: &Path) -> bool {
    unsafe { coffee_stage_rename(src.bytes().as_ptr(), dest.bytes().as_ptr()) }
}
pub(in crate::ota) fn select_recovery() -> bool {
    unsafe { coffee_slot_select_recovery() }
}
pub(in crate::ota) fn restart(delay_ms: u32) {
    unsafe { coffee_slot_restart(delay_ms) }
}
pub(in crate::ota) fn yield_storage() {
    crate::storage::health::sample();
    unsafe { coffee_slot_yield() }
}
pub(in crate::ota) fn operation(name: &'static CStr, active: bool) {
    crate::storage::health::transition(name, active)
}
pub(in crate::ota) fn health() -> u64 {
    coffee_slot_health()
}
pub(in crate::ota) fn save_health(elapsed: u64) {
    nvs::measure(c"main_health_us", elapsed);
}
// The storage task lends its aligned I/O buffer synchronously. Each
// union member is initialized before reading the active view.
#[inline(never)]
#[unsafe(no_mangle)]
pub(crate) unsafe extern "C" fn coffee_update_mount(buffer: *mut u8) -> *const c_char {
    let scratch = unsafe { &mut *buffer.cast::<Scratch>() };
    crate::ota::usb::authority::mount(scratch)
        .err()
        .map_or(ptr::null(), CStr::as_ptr)
}
pub(in crate::ota) fn mark_valid() -> bool {
    coffee_slot_mark_valid()
}

pub(in crate::ota) fn present(path: &CStr) -> bool {
    let mut size = 0;
    unsafe { coffee_stage_size(path.as_ptr().cast(), &mut size) != 0 }
}
pub(in crate::ota) fn panic_context(req: &Request) {
    unsafe { coffee_stage_panic(&req.transaction_id, &req.release_id) }
}
pub(in crate::ota) fn activity() -> u64 {
    super::view::critical(|| unsafe { crate::inbox_adapter::coffee_uart_activity_locked() })
}
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(in crate::ota) use crate::storage::logs::Writer as Log;

#[cfg(not(any(feature = "machine-host", target_arch = "xtensa")))]
pub(crate) struct Log;
#[cfg(not(any(feature = "machine-host", target_arch = "xtensa")))]
impl Log {
    pub(in crate::ota) fn set(&mut self, open: bool) {
        coffee_stage_log(open)
    }
}
pub(in crate::ota) fn metrics() -> [u32; 3] {
    let mut out = [crate::storage::health::sample(), 0, 0];
    unsafe {
        coffee_stage_metrics(&mut out);
    }
    out
}
pub(in crate::ota) fn terminated(out: &mut [u8; 96]) -> &CStr {
    out[95] = 0;
    // The initialized output contains a terminator within this loan.
    unsafe { CStr::from_ptr(out.as_ptr().cast()) }
}
pub(in crate::ota) fn wait_frame(id: &Id) {
    let start = clock();
    loop {
        let elapsed = clock().wrapping_sub(start).min(600_000) as u32;
        if !locked(|s| s.waiting(Some(id), elapsed, 600_000)) {
            break;
        }
        coffee_stage_wait(20);
    }
}
#[derive(Clone, Copy, PartialEq, Eq)]
pub(in crate::ota) enum Boot {
    Valid,
    Pending,
    Other,
    Untracked,
    Error,
}
impl Main {
    pub(in crate::ota) fn layout() -> Option<Self> {
        coffee_stage_layout().map(Self)
    }
    pub(in crate::ota) fn current() -> Option<Self> {
        coffee_stage_running().map(Self)
    }
    pub(in crate::ota) fn state(&self) -> Boot {
        match unsafe { coffee_stage_state(self.0) } {
            1 => Boot::Valid,
            2 => Boot::Pending,
            3 => Boot::Other,
            4 => Boot::Untracked,
            _ => Boot::Error,
        }
    }
    pub(in crate::ota) fn verify(&self, out: &mut [u32; 96]) -> Option<u32> {
        let len = unsafe { coffee_stage_verify(self.0, out) };
        (len != 0).then_some(len)
    }
}
