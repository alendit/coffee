//! The startup allocation and the two queues are handed to a single
//! consumer. Raw slots stay here. No references survive an I/O operation.
use super::{
    database::Handle, delivery_adapter, fit_adapter, request_adapter::worker,
    sqlite_adapter::Store, task::Storage,
};
use crate::{
    Context,
    snapshots::{ShotEvent, ShotLoss},
};
use core::{
    ffi::{CStr, c_char},
    mem::MaybeUninit,
    ptr::null_mut,
};

unsafe extern "C" {
    fn coffee_storage_parts(
        context: Context,
        db: &mut Handle,
        retry: &mut *mut u64,
        query: &mut Context,
        json: &mut Context,
        buffer: &mut Context,
        writer: &mut Context,
        update: &mut Context,
    );
    fn coffee_storage_operation(name: *const c_char);
    fn coffee_storage_receive(request: &mut MaybeUninit<super::request_adapter::Request>) -> bool;
    fn coffee_storage_depth() -> i32;
    #[cfg(not(target_arch = "xtensa"))]
    fn coffee_sd_test_database() -> *const c_char;
    #[link_name = "coffee_storage_sample"]
    pub(super) safe fn sample();
    #[link_name = "coffee_storage_wait"]
    pub(super) safe fn wait();
}
pub(super) fn operation(name: &'static CStr) {
    unsafe { coffee_storage_operation(name.as_ptr()) }
}
pub(super) fn depth() -> Option<u32> {
    u32::try_from(unsafe { coffee_storage_depth() }).ok()
}

pub(super) struct Workspace {
    update: Context,
    db: Handle,
    retry: *mut u64,
    query: Context,
    json: Context,
    buffer: Context,
    writer: Context,
}

const LOSS_OFFSET: usize = size_of::<ShotEvent>().next_multiple_of(align_of::<ShotLoss>());
const _: () = {
    assert!(LOSS_OFFSET + size_of::<ShotLoss>() <= 2048);
    assert!(size_of::<super::request_adapter::Request>() <= 2048);
};

impl Workspace {
    // SAFETY: context belongs to the unique consumer. Its I/O buffer is
    // aligned for each of the three views and disjoint from the query slot.
    unsafe fn take(context: Context) -> Self {
        let mut io = Self {
            update: null_mut(),
            db: None,
            retry: null_mut(),
            query: null_mut(),
            json: null_mut(),
            buffer: null_mut(),
            writer: null_mut(),
        };
        unsafe {
            coffee_storage_parts(
                context,
                &mut io.db,
                &mut io.retry,
                &mut io.query,
                &mut io.json,
                &mut io.buffer,
                &mut io.writer,
                &mut io.update,
            )
        };
        io
    }
    #[cfg(not(target_arch = "xtensa"))]
    pub(super) fn finish(self) {
        // The replay models shutdown only after the final storage turn.
        unsafe {
            self.update.cast::<crate::ota::Consumer>().drop_in_place();
            self.writer.cast::<super::logs::Writer>().drop_in_place();
        }
    }
    pub(super) fn ready(&self) -> bool {
        Store::attach(self.db).available()
    }
    pub(super) fn database_retry(&self) -> u64 {
        unsafe { *self.retry }
    }
    #[inline(always)]
    pub(super) fn open(&mut self, _card: &super::media::Volume, initial: bool) {
        #[cfg(target_arch = "xtensa")]
        let path = c"/sd/coffee-data/coffee.sqlite3".as_ptr();
        #[cfg(not(target_arch = "xtensa"))]
        let path = unsafe { coffee_sd_test_database() };
        // SAFETY: the owner holds a mounted volume and the only live
        // access to the retry deadline and reusable database arena.
        unsafe {
            worker::restore::coffee_db_start(
                self.db,
                self.query.cast(),
                &mut *self.retry,
                path,
                initial,
            );
        }
    }

    #[inline(always)]
    pub(super) fn restore_update(&mut self) -> Result<(), &'static CStr> {
        // SAFETY: scratch is aligned and exclusive. The update owner
        // returns a static diagnostic, never a pointer into scratch.
        let error = unsafe { crate::ota::coffee_update_mount(self.buffer.cast()) };
        if error.is_null() {
            Ok(())
        } else {
            Err(unsafe { CStr::from_ptr(error) })
        }
    }
    #[inline(always)]
    pub(super) fn capture(&mut self, mounted: bool) -> bool {
        // The JSON buffer, writer slot and transient input cannot alias.
        let line = unsafe { &mut *self.json.cast::<super::log_adapter::Line>() };
        let (writer, arena) = self.logs();
        writer.capture(arena, line, mounted)
    }
    #[inline(always)]
    pub(super) fn logs(&mut self) -> (&mut super::logs::Writer, &mut super::log_adapter::Arena) {
        // The task initializes the persistent slot before mounting. Neither
        // view escapes this turn or overlaps a borrowed query or activation.
        unsafe { (&mut *self.writer.cast(), &mut *self.buffer.cast()) }
    }
    #[inline(always)]
    pub(super) fn ota(&mut self, mounted: bool) -> bool {
        // The task initialized both persistent owners before mounting.
        // Scratch occupies a third aligned slot and is borrowed for one turn.
        unsafe {
            crate::ota::coffee_receive_execute(
                &mut *self.update.cast(),
                mounted,
                &mut *self.buffer.cast(),
                &mut *self.writer.cast(),
            )
        }
    }
    #[inline(always)]
    pub(super) fn debug(&mut self) -> bool {
        super::sqlite_adapter::coffee_debug_store(self.db)
    }
    pub(super) fn fitting(&self) -> bool {
        Store::client(self.db)
            .and_then(|db| db.fit_slot())
            .is_some()
    }
    #[inline(always)]
    pub(super) fn fit(&mut self) {
        unsafe {
            fit_adapter::coffee_db_fit_next(self.db, self.query.cast());
        }
    }

    #[inline(always)]
    pub(super) fn receive(&mut self, waiting: &mut bool) -> Option<Event<'_>> {
        // A successful receive initializes the whole event. The exclusive
        // token prevents another read or query before its consumption.
        unsafe {
            let item = &mut *self.buffer.cast::<MaybeUninit<ShotEvent>>();
            delivery_adapter::coffee_storage_take(self.db, item, waiting).then_some(Event(self))
        }
    }

    #[inline(always)]
    fn deliver(&mut self, item: Option<core::ptr::NonNull<ShotEvent>>) -> bool {
        // The aligned loss view follows the event in a disjoint suffix.
        unsafe {
            delivery_adapter::coffee_storage_deliver(
                self.db,
                self.query.cast(),
                &mut *self.retry,
                item.map(|p| p.as_ref()),
                &mut *self.buffer.byte_add(LOSS_OFFSET).cast(),
            )
        }
    }
    #[inline(always)]
    pub(super) fn recover_loss(&mut self) -> bool {
        self.deliver(None)
    }

    #[inline(always)]
    pub(super) fn request(&mut self) -> Option<Job<'_>> {
        // The request and event views overlap. A request borrow excludes
        // a second receive until the first request has been consumed.
        unsafe {
            let slot = &mut *self
                .buffer
                .cast::<MaybeUninit<super::request_adapter::Request>>();
            coffee_storage_receive(slot).then_some(Job(self))
        }
    }
}

pub(super) struct Event<'a>(&'a mut Workspace);
impl Event<'_> {
    #[inline(always)]
    pub(super) fn deliver(self) {
        self.0
            .deliver(core::ptr::NonNull::new(self.0.buffer.cast()));
    }
}
pub(super) struct Job<'a>(&'a mut Workspace);
impl Job<'_> {
    #[inline(always)]
    pub(super) fn run(self) {
        let io = self.0;
        // SAFETY: this token owns a successfully received request.
        unsafe {
            worker::coffee_db_query(
                io.db,
                &mut *io.buffer.cast(),
                io.query.cast(),
                io.json.cast(),
                &mut *io.retry,
            );
        }
    }
}

#[repr(C)]
struct Driver {
    bytes: u32,
    query: u32,
    context: Context,
}

// FreeRTOS supplies the address of the one-shot handoff, initialized
// before task creation. No VM or second task can take the same workspace.
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_storage_task(driver: &mut Driver) {
    if driver.bytes != 2048 || driver.query as usize != super::fit::QUERY_BYTES {
        return;
    }
    let context = core::mem::replace(&mut driver.context, null_mut());
    if context.is_null() {
        return;
    }
    let io = unsafe { Workspace::take(context) };
    unsafe {
        crate::ota::Consumer::init(io.update.cast());
        io.writer
            .cast::<super::logs::Writer>()
            .write(super::logs::Writer::EMPTY)
    };
    let mut storage = Storage::start(io);
    loop {
        storage.cycle();
        #[cfg(not(target_arch = "xtensa"))]
        {
            unsafe extern "C" {
                safe fn coffee_storage_test_finished() -> bool;
            }
            if coffee_storage_test_finished() {
                storage.finish();
                return;
            }
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_storage_test_drain(context: Context, mounted: bool) -> bool {
    super::task::test_drain(&mut unsafe { Workspace::take(context) }, mounted)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_storage_test_query(context: Context) -> bool {
    unsafe { Workspace::take(context) }.query()
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_storage_test_loss(context: Context) -> bool {
    unsafe { Workspace::take(context) }.loss()
}
