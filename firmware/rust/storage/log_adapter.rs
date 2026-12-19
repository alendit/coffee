//! Storage queue and shared snapshot boundary. The storage task alone has
//! the writer and both workspaces. Other tasks may only copy the snapshot.
use super::logs::{self, Catalog, Published, Writer};
use crate::{
    snapshots::{DataPlaneStatus, LogFile, LogRequest},
    transport::capture::Record,
};
use core::{
    cell::UnsafeCell,
    ffi::{CStr, c_char},
    mem::MaybeUninit,
    ptr,
};

unsafe extern "C" {
    fn coffee_slot_lock(enter: bool);
    safe fn coffee_record_wall(seconds: &mut i64, micros: &mut i32) -> bool;
    fn coffee_sd_error(error: *const c_char);
    fn coffee_storage_operation(name: *const c_char);
    fn coffee_log_failure(
        path: &[u8; 48],
        errno: i32,
        stream: bool,
        n: usize,
        requested: usize,
        elapsed: u64,
    );
    fn coffee_log_identity(
        runtime: &mut [u8; 65],
        profile: &mut [u8; 65],
        firmware: &mut [u8; 128],
        transport: &mut [u8; 48],
    );
    fn coffee_uart_storage_pop(out: &mut MaybeUninit<Record>) -> bool;
    #[link_name = "coffee_log_available"]
    pub(super) safe fn available() -> bool;
    #[link_name = "coffee_log_send"]
    pub(super) safe fn send(req: &LogRequest) -> bool;
    fn coffee_log_receive(out: &mut MaybeUninit<LogRequest>) -> bool;
}
pub(super) fn receive() -> Option<LogRequest> {
    let mut slot = MaybeUninit::uninit();
    if unsafe { coffee_log_receive(&mut slot) } {
        Some(unsafe { slot.assume_init() })
    } else {
        None
    }
}
pub(super) fn operation(name: &'static CStr) {
    unsafe { coffee_storage_operation(name.as_ptr()) }
}
pub(super) fn error(error: &'static CStr) {
    unsafe { coffee_sd_error(error.as_ptr()) }
}
pub(super) fn failure(
    path: &[u8; 48],
    errno: i32,
    stream: bool,
    n: usize,
    requested: usize,
    elapsed: u64,
) {
    unsafe { coffee_log_failure(path, errno, stream, n, requested, elapsed) }
}
pub(super) fn wall() -> Option<i64> {
    let mut seconds = 0;
    coffee_record_wall(&mut seconds, &mut 0).then_some(seconds)
}
struct Shared(UnsafeCell<Published>);
// SAFETY: all accesses occur under the data plane lock. Only detached
// scalar and array copies leave the lock.
unsafe impl Sync for Shared {}
static STATUS: Shared = Shared(UnsafeCell::new(Published::EMPTY));
#[inline(always)]
pub(super) fn locked<T>(f: impl FnOnce(&mut Published) -> T) -> T {
    unsafe { coffee_slot_lock(true) };
    let result = f(unsafe { &mut *STATUS.0.get() });
    unsafe { coffee_slot_lock(false) };
    result
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_log_snapshot_locked(out: &mut DataPlaneStatus) {
    // SAFETY: called by the status binding inside its existing critical section.
    unsafe { &*STATUS.0.get() }.snapshot(out);
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_log_files(out: *mut LogFile, capacity: usize) -> usize {
    if out.is_null() || capacity == 0 {
        return 0;
    }
    locked(|p| {
        let n = capacity.min(p.catalog.count);
        // Caller lends at least capacity writable entries disjoint from STATUS.
        unsafe { ptr::copy_nonoverlapping(p.catalog.files.as_ptr(), out, n) };
        n
    })
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_request_log_range(
    name: *const c_char,
    offset: u32,
    length: u16,
) -> u32 {
    if name.is_null() {
        return 0;
    }
    // The binding supplies a C string. Stop at the fixed name limit
    // even for an oversized workspace argument.
    let mut buffer = [0; 48];
    for (i, dst) in buffer.iter_mut().enumerate() {
        let byte = unsafe { *name.add(i) } as u8;
        if byte == 0 {
            return buffer
                .get(..i)
                .map_or(0, |bytes| logs::request(bytes, offset, length));
        }
        *dst = byte;
    }
    0
}

pub(super) type Line = [MaybeUninit<u8>; 1536];
#[repr(C, align(8))]
pub(super) struct Arena([MaybeUninit<u8>; 2048]);
pub(super) struct Input {
    record: MaybeUninit<Record>,
    runtime: [u8; 65],
    profile: [u8; 65],
    firmware: [u8; 128],
    transport: [u8; 48],
}
const _: () = {
    assert!(size_of::<Line>() <= crate::snapshots::SHOT_JOB_RESULT_MAX);
    assert!(size_of::<Writer>() <= 96 && align_of::<Writer>() <= 8);
    assert!(size_of::<Input>() <= size_of::<Arena>() && align_of::<Input>() <= align_of::<Arena>());
    assert!(
        size_of::<Catalog>() <= size_of::<Arena>() && align_of::<Catalog>() <= align_of::<Arena>()
    );
};
impl Arena {
    pub(super) fn catalog(&mut self) -> &mut Catalog {
        // Zero initializes all counts and names. The exclusive arena loan
        // prevents any other operation from reinterpreting the bytes.
        unsafe {
            let p = self.0.as_mut_ptr().cast::<Catalog>();
            p.write_bytes(0, 1);
            &mut *p
        }
    }
    #[inline(always)]
    pub(super) fn pop(&mut self) -> Option<&mut Input> {
        // Only a successful dequeue materializes a record. Identity bytes
        // are filled separately when the mounted writer consumes it.
        unsafe {
            let p = self.0.as_mut_ptr().cast::<Input>();
            if !coffee_uart_storage_pop(&mut *ptr::addr_of_mut!((*p).record)) {
                return None;
            }
            ptr::addr_of_mut!((*p).runtime).write_bytes(0, 1);
            ptr::addr_of_mut!((*p).profile).write_bytes(0, 1);
            ptr::addr_of_mut!((*p).firmware).write_bytes(0, 1);
            ptr::addr_of_mut!((*p).transport).write_bytes(0, 1);
            Some(&mut *p)
        }
    }
}
impl Input {
    #[inline(always)]
    pub(super) fn encode<'a>(&mut self, line: &'a mut Line) -> Option<&'a [u8]> {
        let record = unsafe { self.record.assume_init_ref() };
        unsafe {
            coffee_log_identity(
                &mut self.runtime,
                &mut self.profile,
                &mut self.firmware,
                &mut self.transport,
            )
        };
        fn bytes(x: &[u8]) -> Option<&[u8]> {
            CStr::from_bytes_until_nul(x).ok().map(CStr::to_bytes)
        }
        let n = record.jsonl(
            [
                bytes(&self.runtime)?,
                bytes(&self.profile)?,
                bytes(&self.firmware)?,
                bytes(&self.transport)?,
            ],
            line,
        )?;
        // jsonl initializes exactly the returned prefix followed by NUL.
        Some(unsafe { core::slice::from_raw_parts(line.as_ptr().cast(), n) })
    }
}

// Host-only entry points for the file system and fault injection tests.
// The full machine replay initializes and drives the writer from Storage.
#[cfg(not(any(feature = "machine-host", target_arch = "xtensa")))]
mod fixture {
    use super::*;
    #[unsafe(no_mangle)]
    extern "C" fn coffee_log_start(slot: &mut MaybeUninit<Writer>) -> bool {
        slot.write(Writer::EMPTY).open_current()
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_log_close(slot: &mut Writer) {
        slot.close()
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_log_scan(arena: &mut Arena) {
        logs::refresh(arena)
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_log_prune_oldest() -> bool {
        logs::prune()
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_log_range(slot: &Writer, arena: &mut Arena, mounted: bool) -> bool {
        slot.range(arena, mounted)
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_log_capture(
        slot: &mut Writer,
        arena: &mut Arena,
        line: &mut Line,
        mounted: bool,
    ) -> bool {
        slot.capture(arena, line, mounted)
    }
}
