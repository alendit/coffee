//! The SQLite C ABI is confined here. No operation lends a sqlite3_stmt
//! to another subsystem. The task fence is held for the complete call,
//! including any synchronous SQLite callbacks into the VFS.
use super::super::database::{CONNECTION, FINALIZE};
use super::{DB, Handle, c_void, null_mut};
use core::ptr::NonNull;

pub(super) mod connection;
const MISUSE: i32 = 21;
type Raw = *mut c_void;
unsafe extern "C" {
    fn sqlite3_prepare_v2(
        db: Raw,
        sql: *const u8,
        bytes: i32,
        out: &mut Raw,
        tail: *mut *const u8,
    ) -> i32;
    fn sqlite3_finalize(statement: Raw) -> i32;
}

// SQL is a trusted, terminated firmware constant or a bounded local query.
// A zero ticket on success denotes capacity exhaustion to the driver.
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_stmt_prepare(
    task: Handle,
    store: Handle,
    sql: *const u8,
    ticket: &mut u32,
) -> i32 {
    *ticket = 0;
    DB.access(task, store, |session| {
        let Some(connection) = session.resource(CONNECTION) else {
            return MISUSE;
        };
        let mut prepared = null_mut();
        let code =
            unsafe { sqlite3_prepare_v2(connection.as_ptr(), sql, -1, &mut prepared, null_mut()) };
        if let Some(ptr) = NonNull::new(prepared) {
            if let Some(id) = session.register(ptr) {
                *ticket = id;
            } else {
                // Capacity is fixed. Never lose an unregistered statement.
                unsafe {
                    sqlite3_finalize(prepared);
                }
            }
        }
        code
    })
    .unwrap_or(MISUSE)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_stmt_finalize(task: Handle, ticket: u32) -> i32 {
    DB.with(task, |s| {
        s.retire(ticket)
            .map(|p| unsafe { sqlite3_finalize(p.as_ptr()) })
    })
    .flatten()
    .unwrap_or(MISUSE)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_stmt_drain(task: Handle, store: Handle) {
    DB.access(task, store, |s| {
        while let Some(p) = s.resource(FINALIZE) {
            unsafe {
                sqlite3_finalize(p.as_ptr());
            }
        }
    });
}

// While this borrow exists, a stale ticket, a different task or a
// reentrant hook cannot access the connection, even through the same ID.
// SQLite column data is used synchronously before the next step or reset.
macro_rules! operation {
    ($entry:ident,$driver:ident,($($arg:ident:$ty:ty),*) -> $out:ty,$invalid:expr) => {
        unsafe extern "C" {fn $driver(stmt:Raw,$($arg:$ty),*) -> $out;}
        #[unsafe(no_mangle)]
        unsafe extern "C" fn $entry(task:Handle,ticket:u32,$($arg:$ty),*) -> $out {
            DB.with(task,|session| session.borrow(ticket).map(|statement| {
                unsafe {$driver(statement.driver().as_ptr(),$($arg),*)}
            })).flatten().unwrap_or($invalid)
        }
    }
}
// Destructor is the SQLite ABI sentinel STATIC (0) or TRANSIENT (-1).
operation!(coffee_stmt_step, sqlite3_step, ()->i32, MISUSE);
operation!(coffee_stmt_reset, sqlite3_reset, ()->i32, MISUSE);
operation!(coffee_stmt_clear_bindings, sqlite3_clear_bindings, ()->i32, MISUSE);
operation!(coffee_stmt_bind_null, sqlite3_bind_null, (column:i32)->i32, MISUSE);
operation!(coffee_stmt_bind_int, sqlite3_bind_int, (column:i32,value:i32)->i32, MISUSE);
operation!(coffee_stmt_bind_int64, sqlite3_bind_int64, (column:i32,value:i64)->i32, MISUSE);
operation!(coffee_stmt_bind_double, sqlite3_bind_double, (column:i32,value:f64)->i32, MISUSE);
operation!(coffee_stmt_bind_blob, sqlite3_bind_blob, (column:i32,value:*const c_void,length:i32,destructor:*const c_void)->i32, MISUSE);
operation!(coffee_stmt_bind_text, sqlite3_bind_text, (column:i32,value:*const u8,length:i32,destructor:*const c_void)->i32, MISUSE);
operation!(coffee_stmt_column_int64, sqlite3_column_int64, (column:i32)->i64, 0);
operation!(coffee_stmt_column_int, sqlite3_column_int, (column:i32)->i32, 0);
operation!(coffee_stmt_column_type, sqlite3_column_type, (column:i32)->i32, 0);
operation!(coffee_stmt_column_text, sqlite3_column_text, (column:i32)->*const u8, core::ptr::null());
operation!(coffee_stmt_column_double, sqlite3_column_double, (column:i32)->f64, 0.0);
operation!(coffee_stmt_column_blob, sqlite3_column_blob, (column:i32)->*const c_void, core::ptr::null());
operation!(coffee_stmt_column_bytes, sqlite3_column_bytes, (column:i32)->i32, 0);
