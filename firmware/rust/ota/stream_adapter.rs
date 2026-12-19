//! PSRAM, RTOS handles and the C borrowing boundary for the HTTP stream.
use super::stream::{BLOCK, Body, Transfer};
use core::{
    cell::UnsafeCell,
    ffi::c_void,
    ptr::{self, NonNull},
    sync::atomic::{AtomicBool, Ordering},
};
type Handle = NonNull<c_void>;

unsafe extern "C" {
    safe fn coffee_net_current() -> Handle;
    safe fn coffee_net_limit() -> i32;
    safe fn coffee_net_clock() -> u64;
    fn coffee_net_alloc(bytes: usize) -> Option<NonNull<u8>>;
    fn coffee_net_free(block: NonNull<u8>);
    fn coffee_net_queue(slots: u32) -> Option<Handle>;
    fn coffee_net_delete_queue(queue: Handle);
    fn coffee_net_send(queue: Handle, value: i32, wait: bool) -> bool;
    fn coffee_net_receive(queue: Handle, value: &mut i32, wait_ms: u32) -> bool;
    fn coffee_net_spawn(context: *const c_void) -> Option<Handle>;
    fn coffee_net_delete_task(task: Handle);
    fn coffee_net_park();
    fn coffee_net_read(socket: i32, bytes: *mut u8, count: usize) -> i32;
    fn coffee_net_select(socket: i32) -> i32;
}

pub(super) fn clock() -> u64 {
    coffee_net_clock()
}
// Only descriptors representable in the platform fd_set may reach FD_SET.
pub(super) struct Socket(i32);
impl Socket {
    pub(super) fn borrow(fd: i32) -> Option<Self> {
        (fd >= 0 && fd < coffee_net_limit()).then_some(Self(fd))
    }
    pub(super) fn select(&self) -> i32 {
        unsafe { coffee_net_select(self.0) }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Task(Handle);
pub(super) struct Buffer(NonNull<u8>);
pub(super) struct Queue(Handle);

impl Buffer {
    pub(super) fn new(prefix: &[u8]) -> Option<Self> {
        if prefix.len() > BLOCK as usize {
            return None;
        }
        let data = unsafe { coffee_net_alloc(BLOCK as usize) }?;
        // SAFETY: fresh PSRAM cannot overlap the caller's prefix.
        unsafe { ptr::copy_nonoverlapping(prefix.as_ptr(), data.as_ptr(), prefix.len()) }
        Some(Self(data))
    }
    pub(super) fn read(&self, fd: &Socket, offset: u32, length: u32) -> i32 {
        if offset > BLOCK || length > BLOCK - offset {
            return -2;
        }
        // SAFETY: only the receiver invokes this on a slot taken from
        // available. The storage owner has surrendered its previous view.
        unsafe { coffee_net_read(fd.0, self.0.as_ptr().add(offset as usize), length as usize) }
    }
}
impl Drop for Buffer {
    fn drop(&mut self) {
        unsafe { coffee_net_free(self.0) }
    }
}
impl Queue {
    pub(super) fn new(slots: u32) -> Option<Self> {
        unsafe { coffee_net_queue(slots) }.map(Self)
    }
    pub(super) fn offer(&self, value: i32) -> bool {
        unsafe { coffee_net_send(self.0, value, false) }
    }
    pub(super) fn send(&self, value: i32) {
        // An explicitly interrupted RTOS wait must not lose a lease.
        while !unsafe { coffee_net_send(self.0, value, true) } {}
    }
    pub(super) fn wait(&self) -> i32 {
        loop {
            if let Some(value) = self.take(0) {
                return value;
            }
        }
    }
    pub(super) fn take(&self, wait_ms: u32) -> Option<i32> {
        let mut value = 0;
        unsafe { coffee_net_receive(self.0, &mut value, wait_ms) }.then_some(value)
    }
}
impl Drop for Queue {
    fn drop(&mut self) {
        unsafe { coffee_net_delete_queue(self.0) }
    }
}

// A storage call may never overlap another one. The receiver only has
// shared access to the pinned transfer. Keep the task handle in a
// separate cell so installing it cannot invalidate that shared reference.
struct StreamSlot {
    entered: AtomicBool,
    transfer: UnsafeCell<Option<Transfer>>,
    worker: UnsafeCell<Option<Handle>>,
}
unsafe impl Sync for StreamSlot {}
static STREAM: StreamSlot = StreamSlot {
    entered: AtomicBool::new(false),
    transfer: UnsafeCell::new(None),
    worker: UnsafeCell::new(None),
};
static BODY: Body = Body::new();

impl StreamSlot {
    fn access<T>(&self, call: impl FnOnce(&Self) -> T) -> Option<T> {
        self.entered
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .ok()?;
        let result = call(self);
        self.entered.store(false, Ordering::Release);
        Some(result)
    }

    fn current(&self) -> Option<&Transfer> {
        // SAFETY: only accessed inside the consumer gate. The worker
        // cannot replace the transfer.
        unsafe { &*self.transfer.get() }
            .as_ref()
            .filter(|v| v.owns(Task(coffee_net_current())))
    }

    fn launch(&self, transfer: Transfer) -> bool {
        // SAFETY: IDLE was acquired with the gate held. Publish a stable
        // address before spawning the task. Failed creation starts no task.
        unsafe {
            let tx = (&mut *self.transfer.get()).insert(transfer);
            if let Some(task) = coffee_net_spawn(ptr::from_ref(tx).cast()) {
                *self.worker.get() = Some(task);
                true
            } else {
                *self.transfer.get() = None;
                false
            }
        }
    }

    fn retire(&self) {
        // SAFETY: STOPPING revoked the final consumer loan and the receiver
        // has acknowledged completion. Join before releasing either block.
        unsafe {
            if let Some(task) = (*self.worker.get()).take() {
                coffee_net_delete_task(task);
            }
            *self.transfer.get() = None;
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_body_task(context: *const c_void) {
    // SAFETY: points into STREAM until the storage task joins this worker.
    unsafe { &*context.cast::<Transfer>() }.receive(&BODY);
    unsafe { coffee_net_park() }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub(super) unsafe extern "C" fn coffee_network_stream_start(
    fd: i32,
    prefix: *const u8,
    len: usize,
    total: u32,
) -> bool {
    if len > BLOCK as usize || (len != 0 && prefix.is_null()) {
        return false;
    }
    STREAM.access(|slot| {
        if !BODY.begin(len, total) {
            return false;
        }
        // SAFETY: the HTTP owner lends these bytes until start returns.
        let data = if len == 0 {
            &[]
        } else {
            unsafe { core::slice::from_raw_parts(prefix, len) }
        };
        if Transfer::open(Task(coffee_net_current()), fd, data).is_some_and(|t| slot.launch(t)) {
            true
        } else {
            BODY.finish();
            false
        }
    }) == Some(true)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub(super) unsafe extern "C" fn coffee_network_stream_next(
    bytes: *mut *const u8,
    length: *mut usize,
) -> bool {
    if bytes.is_null() || length.is_null() {
        return false;
    }
    STREAM.access(|slot| {
        let Some((buffer, count)) = slot.current().and_then(|t| t.next(&BODY)) else {
            return false;
        };
        // SAFETY: bytes and length are caller-provided output slots. Only
        // this task may release the resulting view or finish the transfer.
        unsafe {
            *bytes = buffer.0.as_ptr();
            *length = count;
        }
        true
    }) == Some(true)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub(super) extern "C" fn coffee_network_stream_release() {
    STREAM.access(|slot| {
        if let Some(tx) = slot.current() {
            tx.release(&BODY);
        }
    });
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_network_stream_finish() -> *const core::ffi::c_char {
    finish().map_or(ptr::null(), core::ffi::CStr::as_ptr)
}
pub(super) fn finish() -> Option<&'static core::ffi::CStr> {
    let inactive = Some(c"TCP body not active");
    STREAM
        .access(|slot| {
            if !slot.current().is_some_and(|tx| tx.stop(&BODY)) {
                return inactive;
            }
            slot.retire();
            BODY.finish()
        })
        .unwrap_or(inactive)
}
