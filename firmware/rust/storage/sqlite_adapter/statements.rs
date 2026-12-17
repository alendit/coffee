//! The SQLite C ABI is confined here. No operation lends a sqlite3_stmt
//! to another subsystem. The task fence is held for the complete call,
//! including any synchronous SQLite callbacks into the VFS.
use super::super::database::Cleanup;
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

unsafe extern "C" {
    fn sqlite3_close(db: Raw) -> i32;
    fn sqlite3_shutdown() -> i32;
    fn coffee_sql_revoke(store: Handle);
    fn coffee_sql_free(memory: Raw, heap: bool);
}

fn cleanup(task: Handle, owner: Handle, returning: bool) {
    let released = DB.access(task, owner, |session| {
        // SAFETY: the session supplies a live handle of the indicated
        // kind under one exclusive loan. No callback can obtain another.
        let perform = |op| unsafe {
            match op {
                Cleanup::Revoke => coffee_sql_revoke(owner),
                Cleanup::Finalize(stmt) => return sqlite3_finalize(stmt.as_ptr()),
                Cleanup::Close(db) => return sqlite3_close(db.as_ptr()),
                Cleanup::Shutdown => return sqlite3_shutdown(),
                Cleanup::ReleaseStage(stage) => coffee_sql_free(stage.as_ptr(), false),
                Cleanup::ReleaseHeap(heap) => coffee_sql_free(heap.as_ptr(), true),
                Cleanup::Report(message) => connection::coffee_sql_error(owner, message.as_ptr()),
            }
            0
        };
        if returning {
            session.finish_admission(perform)
        } else {
            session.drain(perform)
        }
    });
    if released == Some(true) {
        DB.task
            .store(null_mut(), core::sync::atomic::Ordering::Release);
    }
}

// These are direct imports. Neither a statement nor a ticket ever
// crosses the Rust application boundary.
unsafe extern "C" {
    fn sqlite3_step(statement: Raw) -> i32;
    fn sqlite3_reset(statement: Raw) -> i32;
    fn sqlite3_clear_bindings(statement: Raw) -> i32;
    fn sqlite3_bind_int64(statement: Raw, column: i32, value: i64) -> i32;
    fn sqlite3_bind_double(statement: Raw, column: i32, value: f64) -> i32;
    fn sqlite3_bind_blob(
        statement: Raw,
        column: i32,
        value: *const c_void,
        length: i32,
        destructor: *const c_void,
    ) -> i32;
    fn sqlite3_bind_text(
        statement: Raw,
        column: i32,
        value: *const u8,
        length: i32,
        destructor: *const c_void,
    ) -> i32;
    fn sqlite3_column_int64(statement: Raw, column: i32) -> i64;
    fn sqlite3_column_type(statement: Raw, column: i32) -> i32;
    fn sqlite3_column_text(statement: Raw, column: i32) -> *const u8;
    fn sqlite3_column_double(statement: Raw, column: i32) -> f64;
    fn sqlite3_column_blob(statement: Raw, column: i32) -> *const c_void;
    fn sqlite3_column_bytes(statement: Raw, column: i32) -> i32;
}
