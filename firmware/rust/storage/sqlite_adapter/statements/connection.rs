//! A synchronous loan from the storage task. Each driver call holds the
//! session, including SQLite hooks. Neither the row nor the statement
//! can escape the loan, even when preparation or the first step fails.
use super::{
    CONNECTION, DB, Handle, MISUSE, Raw, null_mut, sqlite3_column_int, sqlite3_column_text,
    sqlite3_finalize, sqlite3_prepare_v2, sqlite3_step,
};
use crate::storage::schema;
use core::ffi::{CStr, c_char};

unsafe extern "C" {
    fn sqlite3_exec(
        db: Raw,
        sql: *const c_char,
        callback: Raw,
        context: Raw,
        error: *mut *mut c_char,
    ) -> i32;
    fn sqlite3_table_column_metadata(
        db: Raw,
        name: *const c_char,
        table: *const c_char,
        column: *const c_char,
        ty: *mut *const c_char,
        collation: *mut *const c_char,
        required: *mut i32,
        key: *mut i32,
        auto_inc: *mut i32,
    ) -> i32;
    fn coffee_sql_transaction(store: Handle, op: u8, code: i32) -> i32;
    fn coffee_sql_error(store: Handle, message: *const c_char);
    fn coffee_sql_failed(store: Handle, operation: *const c_char, code: i32) -> i32;
}

pub(in crate::storage) struct Store {
    task: Handle,
    owner: Handle,
}

impl Store {
    fn access(&mut self, f: impl FnOnce(Raw) -> i32) -> i32 {
        DB.access(self.task, self.owner, |s| {
            s.resource(CONNECTION).map(|p| f(p.as_ptr()))
        })
        .flatten()
        .unwrap_or(MISUSE)
    }

    pub(in crate::storage) fn error(&mut self, message: &CStr, code: i32) -> i32 {
        unsafe { coffee_sql_error(self.owner, message.as_ptr()) }
        code
    }
    pub(in crate::storage) fn detail(&mut self, message: &[u8; 128]) {
        if message[127] == 0 {
            // SAFETY: the final byte terminates the bounded diagnostic.
            unsafe { coffee_sql_error(self.owner, message.as_ptr().cast()) }
        }
    }
    pub(in crate::storage) fn failed(&mut self, operation: &CStr, code: i32) -> i32 {
        unsafe { coffee_sql_failed(self.owner, operation.as_ptr(), code) }
    }
    pub(in crate::storage) fn transaction(&mut self, op: u8, code: i32) -> i32 {
        unsafe { coffee_sql_transaction(self.owner, op, code) }
    }
    pub(in crate::storage) fn exec(&mut self, sql: &CStr) -> i32 {
        self.access(|db| unsafe {
            sqlite3_exec(db, sql.as_ptr(), null_mut(), null_mut(), null_mut())
        })
    }
    pub(in crate::storage) fn metadata(&mut self, table: &CStr, column: &CStr) -> i32 {
        self.access(|db| unsafe {
            sqlite3_table_column_metadata(
                db,
                c"main".as_ptr(),
                table.as_ptr(),
                column.as_ptr(),
                null_mut(),
                null_mut(),
                null_mut(),
                null_mut(),
                null_mut(),
            )
        })
    }
    fn first(&mut self, sql: &CStr, missing: i32, row: impl FnOnce(Raw) -> i32) -> i32 {
        self.access(|db| {
            let mut statement = null_mut();
            // SAFETY: sql is a terminated constant. The live connection is
            // exclusively borrowed until the local statement is finalized.
            let mut rc = unsafe {
                sqlite3_prepare_v2(db, sql.as_ptr().cast(), -1, &mut statement, null_mut())
            };
            if statement.is_null() {
                return if rc == 0 { MISUSE } else { rc };
            }
            if rc == 0 {
                rc = match unsafe { sqlite3_step(statement) } {
                    100 => row(statement),
                    101 => missing,
                    other => other,
                };
            }
            let end = unsafe { sqlite3_finalize(statement) };
            if rc == 0 { end } else { rc }
        })
    }
    pub(in crate::storage) fn integer(&mut self, sql: &CStr, missing: i32, value: &mut i32) -> i32 {
        self.first(sql, missing, |s| {
            *value = unsafe { sqlite3_column_int(s, 0) };
            0
        })
    }
    pub(in crate::storage) fn text(
        &mut self,
        sql: &CStr,
        missing: i32,
        read: impl FnOnce(&[u8]) -> i32,
    ) -> i32 {
        self.first(sql, missing, |s| {
            let p = unsafe { sqlite3_column_text(s, 0) };
            if p.is_null() {
                return missing;
            }
            // SAFETY: count follows the UTF-8 conversion. The slice
            // cannot be retained beyond this call or survive finalize.
            let count = unsafe { super::sqlite3_column_bytes(s, 0) };
            if count < 0 {
                return missing;
            }
            read(unsafe { core::slice::from_raw_parts(p, count as usize) })
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_schema_apply(task: Handle, owner: Handle, existed: bool) -> i32 {
    let mut store = Store { task, owner };
    schema::apply(&mut store, existed).err().unwrap_or(0)
}
