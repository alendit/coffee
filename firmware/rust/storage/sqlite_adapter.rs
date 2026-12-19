//! One SQLite allocator and VFS per firmware image. The platform supplies
//! the calling task identity on every operation. Foreign callers cannot
//! inspect the session. A raw driver argument lasts one SQLite call.
use super::database::{Handle, Session};
use core::{
    cell::{Cell, UnsafeCell},
    ffi::c_void,
    ptr::null_mut,
    sync::atomic::{AtomicPtr, Ordering},
};

struct Database {
    task: AtomicPtr<c_void>,
    session: UnsafeCell<Session>,
    borrowed: Cell<bool>,
}

// SAFETY: only the winning task can touch the cells. Reject a nested
// operation from the VFS or a SQLite hook before constructing another loan.
// Claim/release bracket the entire lifetime of this task's connection.
unsafe impl Sync for Database {}

static DB: Database = Database {
    task: AtomicPtr::new(null_mut()),
    session: UnsafeCell::new(Session::new()),
    borrowed: Cell::new(false),
};

impl Database {
    fn with<T>(&self, task: Handle, f: impl FnOnce(&mut Session) -> T) -> Option<T> {
        if self.task.load(Ordering::Acquire) != task?.as_ptr() || self.borrowed.replace(true) {
            return None;
        }
        // SAFETY: checked the unique task before creating the borrow.
        let result = f(unsafe { &mut *self.session.get() });
        self.borrowed.set(false);
        Some(result)
    }

    fn access<T>(
        &self,
        task: Handle,
        store: Handle,
        f: impl FnOnce(&mut Session) -> T,
    ) -> Option<T> {
        self.with(task, |s| s.owns(store).then(|| f(s))).flatten()
    }
}

fn claim(task: Handle, store: Handle) -> bool {
    let (Some(task), Some(store)) = (task, store) else {
        return false;
    };
    if DB
        .task
        .compare_exchange(
            null_mut(),
            task.as_ptr(),
            Ordering::Acquire,
            Ordering::Relaxed,
        )
        .is_err()
    {
        return false;
    }
    // SAFETY: no other claimant can borrow until release.
    unsafe { &mut *DB.session.get() }.acquire(store);
    true
}

fn release(task: Handle, store: Handle) {
    if DB.access(task, store, Session::release) == Some(true) {
        DB.task.store(null_mut(), Ordering::Release);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_current(task: Handle, store: Handle) -> bool {
    DB.with(task, |s| s.owns(store)) == Some(true)
}

// Host fault injection needs a native SQLite handle to install hooks.
// There is no operation on device for exporting a connection.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_test_connection(task: Handle, store: Handle) -> Handle {
    DB.access(task, store, |s| s.connection()).flatten()
}

mod statements;
pub(super) use statements::connection::ProfileWrite;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(super) use statements::connection::debug::coffee_debug_store;

// Preserve pointer alignment in both the binding and queued records,
// including the numeric prefix when copied on a 64-bit host.
#[repr(C)]
pub(super) struct RecipeEdit {
    pub(super) fields: crate::snapshots::RecipeFields,
    pub(super) profile: *const ProfileWrite,
}
pub(super) use statements::connection::{Store, cache::Cursor};
