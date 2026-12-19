//! The PSRAM block lives until reset. The parser reservation covers both
//! command decoding and submission with the VM lock released. The display
//! task can copy the published part independently while a frame is parsed.
use super::{admit::op::MAX_COMMANDS, capture_adapter::geometry, mailbox::Frame};
use crate::snapshots::{DisplayLayout as Layout, Graph, UiCommand};
use core::{
    ptr,
    sync::atomic::{AtomicPtr, AtomicU32, Ordering},
};

struct Mailbox {
    commands: [UiCommand; MAX_COMMANDS],
    graph: Graph,
    published: Layout,
}
const _: () = assert!(size_of::<Mailbox>() <= 32 * 1024);

static MAILBOX: AtomicPtr<Mailbox> = AtomicPtr::new(ptr::null_mut());
static ATTEMPTED: AtomicU32 = AtomicU32::new(0);
static PARSER: AtomicU32 = AtomicU32::new(0);

unsafe extern "C" {
    fn coffee_layout_allocate(size: usize) -> *mut core::ffi::c_void;
    fn coffee_layout_storage(available: bool, errors: u32);
    fn coffee_layout_lock(wait: bool) -> bool;
    fn coffee_layout_unlock();
    fn coffee_layout_published(generation: u32, count: u16);
}

#[unsafe(no_mangle)]
#[inline(never)]
pub(crate) extern "C" fn coffee_layout_open() -> bool {
    // Startup is serialized. A reattach keeps the existing block and
    // never retries a failed allocation against the internal heap.
    if ATTEMPTED.swap(1, Ordering::Relaxed) != 0 {
        return !MAILBOX.load(Ordering::Acquire).is_null();
    }
    // SAFETY: the allocator supplies a fresh, aligned zeroed block. All
    // mailbox records contain integers only. Zero denotes an empty layout.
    let slot = unsafe { coffee_layout_allocate(size_of::<Mailbox>()) }.cast::<Mailbox>();
    let available = !slot.is_null();
    MAILBOX.store(slot, Ordering::Release);
    unsafe { coffee_layout_storage(available, u32::from(!available)) };
    available
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_layout_parse_begin(
    commands: &mut *mut UiCommand,
    graph: &mut *mut Graph,
) -> bool {
    let slot = MAILBOX.load(Ordering::Acquire);
    if slot.is_null() || PARSER.swap(1, Ordering::Acquire) != 0 {
        return false;
    }
    // SAFETY: only this parser can touch these two fields until parse_end.
    // Never form a reference to the whole block during either loan.
    unsafe {
        *commands = (&raw mut (*slot).commands).cast();
        *graph = &raw mut (*slot).graph;
    }
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_layout_parse_end() {
    // The binding has finished with the commands and graph, including on
    // a rejected parse. No borrowed pointers survive this release.
    PARSER.store(0, Ordering::Release);
}

unsafe fn frame<'a>(
    commands: *const UiCommand,
    count: usize,
    graph: *const Graph,
    expected: u32,
) -> Option<Frame<'a>> {
    if commands.is_null() || !(1..=MAX_COMMANDS).contains(&count) {
        return None;
    }
    // SAFETY: the caller keeps the initialized parser inputs immutable
    // for this admission. They are disjoint from the retained layout.
    let commands = unsafe { core::slice::from_raw_parts(commands, count) };
    Frame::admit(commands, unsafe { graph.as_ref() }, expected, geometry())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_display_ui_validate_for_geometry(
    commands: *const UiCommand,
    count: usize,
    graph: *const Graph,
    expected: u32,
) -> bool {
    !MAILBOX.load(Ordering::Acquire).is_null()
        && unsafe { frame(commands, count, graph, expected) }.is_some()
}

fn locked(wait: bool, action: impl FnOnce(&mut Layout) -> bool) -> bool {
    let slot = MAILBOX.load(Ordering::Acquire);
    if slot.is_null() || !unsafe { coffee_layout_lock(wait) } {
        return false;
    }
    // SAFETY: the UI mutex excludes the publisher, display snapshot and
    // rotation invalidation. The parser fields are never borrowed here.
    let result = action(unsafe { &mut (*slot).published });
    unsafe { coffee_layout_unlock() };
    result
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_display_ui_submit_for_geometry(
    commands: *const UiCommand,
    count: usize,
    graph: *const Graph,
    expected: u32,
) -> bool {
    locked(true, |layout| {
        // Rotation can complete between validation and obtaining the mutex.
        let Some(input) = (unsafe { frame(commands, count, graph, expected) }) else {
            return false;
        };
        if !layout.publish(input) {
            return false;
        }
        // Identical frames refresh the timestamp without another generation.
        unsafe { coffee_layout_published(layout.generation, layout.count) };
        true
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_layout_snapshot(out: &mut Layout) -> bool {
    // The panel task exclusively owns its detached, zero-initialized buffer.
    locked(false, |layout| layout.snapshot(out, geometry().generation))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_layout_invalidate_locked() {
    let slot = MAILBOX.load(Ordering::Acquire);
    if !slot.is_null() {
        // Rotation retains the UI mutex across canvas replacement. If no
        // mutex was allocated, neither publication nor snapshot can enter.
        unsafe { (*slot).published.invalidate() };
    }
}
