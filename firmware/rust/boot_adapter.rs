//! FreeRTOS resources are opaque. The gate grants a single caller access
//! to startup and rejects reentry without spinning or holding a shared lock.
use crate::boot::Startup;
use core::{
    cell::UnsafeCell,
    ffi::{CStr, c_char, c_void},
    mem,
    ptr::{self, NonNull},
    sync::atomic::{AtomicPtr, AtomicU32, Ordering},
};

struct Slot(UnsafeCell<Startup>);
// SAFETY: STARTING serializes all access. A failed attempt can be
// retried on a different attaching task only after the release store.
unsafe impl Sync for Slot {}
static STATE: Slot = Slot(UnsafeCell::new(Startup::EMPTY));
static STARTING: AtomicU32 = AtomicU32::new(0);
static STARTED: AtomicU32 = AtomicU32::new(0);
static BREW_WORKSPACE: AtomicPtr<c_void> = AtomicPtr::new(ptr::null_mut());

#[inline(never)]
#[unsafe(no_mangle)]
pub(crate) extern "C" fn coffee_data_plane_start() -> bool {
    if STARTING.swap(1, Ordering::Acquire) != 0 {
        return false;
    }
    // SAFETY: only the successful claimant can borrow the startup state.
    let result = unsafe { &mut *STATE.0.get() }.start();
    STARTING.store(0, Ordering::Release);
    result
}

#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_started() -> bool {
    STARTED.load(Ordering::Acquire) != 0
}

pub(super) fn started() {
    STARTED.store(1, Ordering::Release);
    // SAFETY: called once after publication, outside every driver lock.
    unsafe { coffee_startup_diagnostics_started() }
}

// Exactly one brew task can consume the PSRAM scratch, even if a workspace
// is replaced between publication and the first task turn.
#[unsafe(no_mangle)]
extern "C" fn coffee_boot_take_brew() -> *mut c_void {
    BREW_WORKSPACE.swap(ptr::null_mut(), Ordering::AcqRel)
}

#[repr(C)]
#[derive(Default)]
pub(super) struct Heap {
    free: u32,
    largest: u32,
}

type Handle = NonNull<c_void>;
pub(super) struct Pump(Option<Handle>);

unsafe extern "C" {
    fn coffee_startup_diagnostics_begin() -> bool;
    fn coffee_startup_diagnostics_checkpoint(
        stage: *const c_char,
        task: *const c_char,
        status: *const c_char,
        error: *const c_char,
    );
    fn coffee_startup_diagnostics_started();
    #[link_name = "coffee_startup_diagnostics_flush"]
    pub(super) safe fn flush();
    fn coffee_start_heap(out: &mut Heap);
    fn coffee_start_failure(stage: *const c_char, before: &Heap) -> *const c_char;
    #[link_name = "coffee_start_initialize"]
    pub(super) safe fn initialize();
    #[link_name = "coffee_start_capture_lock"]
    pub(super) safe fn capture_lock() -> bool;
    #[link_name = "coffee_start_ui_lock"]
    pub(super) safe fn ui_lock() -> bool;
    #[link_name = "coffee_data_plane_display_ui_error"]
    pub(super) safe fn ui_error();
    #[link_name = "coffee_data_plane_control_owner_wake_init"]
    pub(super) safe fn wake_init() -> bool;
    #[link_name = "coffee_start_ring"]
    pub(super) safe fn ring() -> bool;
    #[link_name = "coffee_start_reset_capture"]
    pub(super) safe fn reset_capture();
    fn coffee_start_reserve(resource: u8, input: Option<Handle>) -> Option<Handle>;
    fn coffee_start_release(resource: u8, token: Handle);
    fn coffee_start_bind(events: Handle, jobs: Handle, logs: Handle, ota: Handle);
    #[link_name = "coffee_start_unbind"]
    safe fn unbind();
    fn coffee_start_publish(queue: Handle);
    fn coffee_start_storage(storage: Handle) -> bool;
    #[link_name = "coffee_start_gate"]
    pub(super) safe fn gate() -> bool;
    fn coffee_start_reader(telemetry: Handle) -> bool;
    #[link_name = "coffee_start_wait"]
    pub(super) safe fn wait() -> bool;
    #[link_name = "coffee_start_touch"]
    pub(super) safe fn touch() -> bool;
    #[link_name = "coffee_start_touch_ready"]
    pub(super) safe fn publish_touch(ready: bool);
    #[link_name = "coffee_start_display"]
    pub(super) safe fn display() -> bool;
    fn coffee_start_pump() -> Option<Handle>;
    fn coffee_start_pump_ready(task: Option<Handle>) -> bool;
    #[link_name = "coffee_data_plane_pump_strength_startup_notify"]
    pub(super) safe fn notify_pump();
}

pub(super) fn begin() {
    unsafe {
        coffee_startup_diagnostics_begin();
    }
}

pub(super) fn checkpoint(
    stage: &'static CStr,
    status: &'static CStr,
    error: Option<&'static CStr>,
) {
    // All four strings have static lifetime, including deferred diagnostics.
    unsafe {
        coffee_startup_diagnostics_checkpoint(
            stage.as_ptr(),
            c"main".as_ptr(),
            status.as_ptr(),
            error.map_or(ptr::null(), CStr::as_ptr),
        );
    }
}

pub(super) fn sample() -> Heap {
    let mut before = Heap::default();
    unsafe { coffee_start_heap(&mut before) };
    before
}

pub(super) fn failure(stage: &'static CStr, before: Heap) {
    unsafe {
        coffee_start_failure(stage.as_ptr(), &before);
    }
}

pub(super) fn task_failure(stage: &'static CStr, before: Heap) {
    // SAFETY: only this attaching caller writes the terminated diagnostic.
    // The health owner takes its own bounded copy before we return.
    let text = unsafe { CStr::from_ptr(coffee_start_failure(stage.as_ptr(), &before)) };
    crate::storage::health::error(text);
}

pub(super) fn pump() -> Pump {
    Pump(unsafe { coffee_start_pump() })
}

pub(super) fn publish_pump(task: Pump) -> bool {
    // A successful creation returns the permanent task handle. The pump
    // owner records either that handle or the failed creation exactly once.
    unsafe { coffee_start_pump_ready(task.0) }
}

include!(concat!(env!("OUT_DIR"), "/boot_resources.rs"));

// Unpublished handles are linear. Only successful worker creation disarms
// cleanup. For a static queue the control block must be deleted before
// FreeRTOS loses access to the item array.
struct Reservation<const KIND: u8>(Handle);

impl<const KIND: u8> Reservation<KIND> {
    fn new(name: &'static CStr, input: Option<Handle>) -> Option<Self> {
        let before = sample();
        // SAFETY: callers pair the static control block with its own item
        // array. Other constructors take no input and return a fresh token.
        match unsafe { coffee_start_reserve(KIND, input) } {
            Some(handle) => Some(Self(handle)),
            None => {
                failure(name, before);
                None
            }
        }
    }
}

impl<const KIND: u8> Drop for Reservation<KIND> {
    fn drop(&mut self) {
        // SAFETY: only an untransferred token reaches this destructor.
        unsafe { coffee_start_release(KIND, self.0) }
    }
}

struct Queue<const BUFFER: u8, const QUEUE: u8> {
    control: Reservation<QUEUE>,
    _items: Reservation<BUFFER>,
}

impl<const BUFFER: u8, const QUEUE: u8> Queue<BUFFER, QUEUE> {
    fn new(buffer: &'static CStr, queue: &'static CStr) -> Option<Self> {
        let items = Reservation::new(buffer, None)?;
        let control = Reservation::new(queue, Some(items.0))?;
        Some(Self {
            control,
            _items: items,
        })
    }
}

pub(super) struct Queues {
    ota: Reservation<OTA>,
    logs: Reservation<LOGS>,
    jobs: Queue<JOB_ITEMS, JOBS>,
    events: Queue<EVENT_ITEMS, EVENTS>,
    captures: Queue<CAPTURE_ITEMS, CAPTURES>,
}

impl Queues {
    pub(super) fn allocate() -> Option<Self> {
        let captures = Queue::new(c"telemetry PSRAM buffer", c"telemetry static queue")?;
        let events = Queue::new(c"shot event PSRAM buffer", c"shot event static queue")?;
        let jobs = Queue::new(c"shot job queue", c"shot job queue")?;
        let logs = Reservation::new(c"storage log queue", None)?;
        let ota = Reservation::new(c"OTA queue", None)?;
        Some(Self {
            ota,
            logs,
            jobs,
            events,
            captures,
        })
    }

    pub(super) fn bind(self) -> Bound {
        // SAFETY: storage is not running. Failed creation unbinds before
        // these queue handles can drop. Successful creation retains them.
        unsafe {
            coffee_start_bind(
                self.events.control.0,
                self.jobs.control.0,
                self.logs.0,
                self.ota.0,
            )
        }
        Bound(self)
    }
}

pub(super) struct Bound(Queues);
impl Drop for Bound {
    fn drop(&mut self) {
        // Remove all published pointers before dropping the queues.
        unbind();
    }
}

impl Bound {
    pub(super) fn publish(self) {
        unsafe { coffee_start_publish(self.0.captures.control.0) };
        mem::forget(self);
    }
}

pub(super) struct Storage(Reservation<SHOTS>);
impl Storage {
    pub(super) fn allocate() -> Option<Self> {
        let name = c"shot query PSRAM buffers";
        let storage = Reservation::new(name, None)?;
        let before = sample();
        // SAFETY: JSON is an owned suballocation of this exact storage
        // block. Its destructor releases both allocations on rollback.
        if unsafe { coffee_start_reserve(JSON, Some(storage.0)) }.is_none() {
            failure(name, before);
            return None;
        }
        Some(Self(storage))
    }

    pub(super) fn launch(self) -> Result<(), Self> {
        if unsafe { coffee_start_storage(self.0.0) } {
            mem::forget(self);
            Ok(())
        } else {
            Err(self)
        }
    }
}

pub(super) struct Telemetry(Reservation<TELEMETRY>);
impl Telemetry {
    pub(super) fn allocate() -> Option<Self> {
        Reservation::new(c"telemetry state PSRAM", None).map(Self)
    }

    pub(super) fn launch(self) -> Result<(), Self> {
        if unsafe { coffee_start_reader(self.0.0) } {
            mem::forget(self);
            Ok(())
        } else {
            Err(self)
        }
    }
}

pub(super) struct Brew(Reservation<BREW>);
impl Brew {
    pub(super) fn allocate() -> Option<Self> {
        Reservation::new(c"brew pump decision scratch PSRAM", None).map(Self)
    }

    pub(super) fn publish(self) {
        BREW_WORKSPACE.store(self.0.0.as_ptr(), Ordering::Release);
        mem::forget(self);
    }
}

use crate::{
    brew::{observations::Observations, recipes::Recipes},
    pump::state::Owner,
    snapshots::{DataPlaneStatus, MachineSnapshot},
};

pub(super) struct Binding<'a> {
    pub machine: &'a mut MachineSnapshot,
    pub status: &'a mut DataPlaneStatus,
    pub readings: &'a mut Observations,
    pub pump: &'a mut Owner,
    pub recipes: &'a mut Recipes,
    _locked: (),
}

// SAFETY: only coffee_boot_bind_locked constructs a Binding, and the
// caller holds the data-plane lock throughout. The shared owners below
// are disjoint from the five exclusive loans and retain no references.
impl Binding<'_> {
    pub fn targets(&self) -> (f32, f32, bool) {
        unsafe { crate::job_adapter::targets_locked() }
    }

    pub fn bind_storage(&mut self) {
        unsafe { crate::storage::bind_locked() }
    }

    pub fn take_wake(&mut self) -> Option<u64> {
        unsafe { crate::identity_adapter::take_locked() }
    }

    pub fn bind_telemetry(&mut self, now: u64) {
        unsafe { crate::inbox_adapter::bind_locked(now) }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_boot_bind_locked(
    machine: &mut MachineSnapshot,
    status: &mut DataPlaneStatus,
    readings: &mut Observations,
    pump: &mut Owner,
    recipes: &mut Recipes,
    capacity: u32,
    now: u64,
) {
    unsafe { crate::display::reset_touch_locked() };
    Binding {
        machine,
        status,
        readings,
        pump,
        recipes,
        _locked: (),
    }
    .bind(capacity, now);
}
