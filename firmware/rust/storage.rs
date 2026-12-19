//! The storage task owns the media lease and database workspace from startup.
//! Each call borrows them synchronously for one bounded operation. The native
//! side never decides which queue, retry or maintenance step runs next.
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod admission;
mod corrections;
mod corrections_adapter;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod database;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod debug;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod delivery;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod delivery_adapter;
mod events;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod fit;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod fit_adapter;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod history;
mod json;
#[cfg(not(target_arch = "xtensa"))]
mod json_adapter;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod learning;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod queries;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod query;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod recipes;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod request;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod request_adapter;
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
mod restore;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod schema;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod sqlite_adapter;
use crate::Context;
use core::ptr::NonNull;

#[derive(Clone, Copy, Default)]
#[repr(u8)]
enum Operation {
    #[default]
    Initial,
    Deferred,
    Capture,
    Event,
    Loss,
    Fit,
    Query,
    Debug,
    Log,
    History,
    Ota,
    Flush,
    Mount,
    Database,
    Sample,
    Wait,
}

#[derive(Default)]
#[repr(C)]
struct Turn {
    now: u64,
    database_retry: u64,
    op: Operation,
    mounted: bool,
    ready: bool,
    fit: bool,
    waiting_close: bool,
    queued: bool,
    done: bool,
}
callback!(invoke, Service, (turn: &mut Turn) -> bool);

#[repr(C)]
pub struct Driver {
    service: Service,
    context: Context,
}

struct Workspace {
    handle: NonNull<core::ffi::c_void>,
    service: Service,
    turn: Turn,
}

impl Workspace {
    fn take(driver: &mut Driver) -> Option<Self> {
        let handle = NonNull::new(core::mem::replace(
            &mut driver.context,
            core::ptr::null_mut(),
        ))?;
        Some(Self {
            handle,
            service: driver.service,
            turn: Turn::default(),
        })
    }

    fn perform(&mut self, op: Operation) -> Option<bool> {
        self.turn.op = op;
        self.turn.done = false;
        invoke(self.service, self.handle.as_ptr(), &mut self.turn).then_some(self.turn.done)
    }

    fn optional(&mut self) -> Option<bool> {
        if self.turn.mounted {
            Some(!self.perform(Operation::Deferred)?)
        } else {
            // Complete requests with unavailable receipts. UART capture
            // must keep draining even if no volume could be mounted.
            Some(true)
        }
    }

    fn shots(&mut self, activity: &mut Activity) -> Option<()> {
        if self.turn.mounted && self.turn.ready {
            Database(self).drain(activity)?;
        }
        Some(())
    }
}

#[derive(Default)]
struct Activity {
    record: bool,
    operation: bool,
}

impl Activity {
    fn stored(&mut self) {
        self.operation = true;
        self.record = true;
    }
}

// Only construct this exclusive borrow after successful mount and open.
// A write failure can invalidate the connection before the next operation.
struct Database<'a>(&'a mut Workspace);

impl Database<'_> {
    fn drain(self, activity: &mut Activity) -> Option<()> {
        let io = self.0;
        io.turn.waiting_close = false;
        for _ in 0..4 {
            if !io.turn.ready || !io.perform(Operation::Event)? {
                break;
            }
            activity.stored();
        }
        if !io.turn.ready {
            return Some(());
        }
        activity.operation |= io.perform(Operation::Loss)?;
        if !io.turn.ready || (!io.turn.waiting_close && io.turn.queued) {
            return Some(());
        }
        // The fit and the query use the same scratch. When another close is
        // waiting in the FIFO the first fit must release its slot first.
        if io.perform(if io.turn.fit {
            Operation::Fit
        } else {
            Operation::Query
        })? {
            activity.stored();
        }
        Some(())
    }
}

struct Storage {
    io: Workspace,
    retry: u64,
    flush: u64,
}

impl Storage {
    fn start(mut io: Workspace) -> Option<Self> {
        io.perform(Operation::Initial)?;
        let now = io.turn.now;
        Some(Self {
            io,
            retry: now.wrapping_add(5_000_000),
            flush: now.wrapping_add(1_000_000),
        })
    }

    fn cycle(&mut self) -> Option<()> {
        use Operation::*;
        let io = &mut self.io;
        let mut activity = Activity::default();
        if io.optional()? {
            for _ in 0..4 {
                if !io.perform(Capture)? {
                    break;
                }
                activity.record = true;
                activity.operation |= io.turn.mounted;
            }
        }
        io.shots(&mut activity)?;
        if io.turn.mounted && io.optional()? && io.turn.ready {
            activity.operation |= io.perform(Debug)?;
        }
        if io.optional()? {
            activity.operation |= io.perform(Log)?;
        }
        if io.optional()? {
            activity.operation |= io.perform(History)?;
        }
        activity.operation |= io.perform(Ota)?;
        let now = io.turn.now;
        if io.turn.mounted {
            if now >= self.flush && io.optional()? {
                io.perform(Flush)?;
                self.flush = now.wrapping_add(1_000_000);
                activity.operation = true;
            }
        } else if now >= self.retry {
            io.perform(Mount)?;
            self.retry = io.turn.now.wrapping_add(5_000_000);
            activity.operation = true;
        }
        if io.turn.mounted && !io.turn.ready && now >= io.turn.database_retry {
            io.perform(Database)?;
            activity.operation = true;
        }
        if activity.operation {
            io.perform(Sample)?;
        }
        if !activity.record {
            io.perform(Wait)?;
        }
        Some(())
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_storage_task(driver: &mut Driver) {
    if let Some(mut owner) = Workspace::take(driver).and_then(Storage::start) {
        while owner.cycle().is_some() {}
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_storage_test_drain(
    service: Service,
    context: Context,
    mounted: bool,
    ready: bool,
) -> bool {
    let Some(mut io) = Workspace::take(&mut Driver { service, context }) else {
        return false;
    };
    io.turn.ready = ready;
    io.turn.mounted = mounted;
    let mut activity = Activity::default();
    io.shots(&mut activity).is_some() && activity.operation
}
