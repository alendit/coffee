//! One SQLite allocator and VFS per firmware image. The platform supplies
//! the calling task identity on every operation. Foreign callers cannot
//! inspect the session. A raw driver argument lasts one SQLite call.
use super::database::{Handle, Session};
use core::{
    cell::UnsafeCell,
    ffi::c_void,
    ptr::null_mut,
    sync::atomic::{AtomicPtr, Ordering},
};

struct Database {
    task: AtomicPtr<c_void>,
    session: UnsafeCell<Session>,
}

// SAFETY: the winning task is the sole reader and writer of session.
// The task token must be unique and stable until release. None of the
// callbacks below enter SQLite, yield to, or reenter the owner. Every
// borrow ends before returning to the driver, including during teardown.
unsafe impl Sync for Database {}

static DB: Database = Database {
    task: AtomicPtr::new(null_mut()),
    session: UnsafeCell::new(Session::new()),
};

impl Database {
    fn with<T>(&self, task: Handle, f: impl FnOnce(&mut Session) -> T) -> Option<T> {
        if self.task.load(Ordering::Acquire) != task?.as_ptr() {
            return None;
        }
        // SAFETY: checked the unique task before creating the borrow.
        Some(f(unsafe { &mut *self.session.get() }))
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

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_claim(task: Handle, store: Handle) -> bool {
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

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_release(task: Handle, store: Handle) {
    if DB.access(task, store, Session::release) == Some(true) {
        DB.task.store(null_mut(), Ordering::Release);
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_current(task: Handle, store: Handle) -> bool {
    DB.with(task, |s| s.owns(store)) == Some(true)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_attach(task: Handle, store: Handle, op: u8, value: Handle) -> bool {
    DB.access(task, store, |s| s.attach(op, value)) == Some(true)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_resource(task: Handle, store: Handle, op: u8) -> Handle {
    DB.access(task, store, |s| s.resource(op)).flatten()
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_event(task: Handle, store: Handle, op: u8, code: i32) -> bool {
    DB.access(task, store, |s| s.event(op, code)) == Some(true)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_transaction(
    task: Handle,
    store: Handle,
    request: u8,
    previous: u8,
    code: &mut i32,
    receipt: i32,
    autocommit: bool,
) -> u8 {
    DB.access(task, store, |s| {
        s.transaction(request, previous, code, receipt, autocommit)
    })
    .unwrap_or(0)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_register(task: Handle, store: Handle, statement: Handle) -> u32 {
    DB.access(task, store, |s| statement.and_then(|ptr| s.register(ptr)))
        .flatten()
        .unwrap_or(0)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_borrow(task: Handle, ticket: u32) -> Handle {
    DB.with(task, |s| s.borrow(ticket).map(|stmt| stmt.driver()))
        .flatten()
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_retire(task: Handle, ticket: u32) -> Handle {
    DB.with(task, |s| s.retire(ticket)).flatten()
}
