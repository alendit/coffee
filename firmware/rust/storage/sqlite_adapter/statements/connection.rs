//! A synchronous loan from the storage task. Each driver call holds the
//! session, including SQLite hooks. Neither the row nor the statement
//! can escape the loan, even when preparation or the first step fails.
use super::{
    DB, Handle, MISUSE, Raw, null_mut, sqlite3_column_int, sqlite3_column_text, sqlite3_finalize,
    sqlite3_prepare_v2, sqlite3_step,
};
mod startup;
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
    fn sqlite3_get_autocommit(db: Raw) -> i32;
    fn coffee_sql_message(
        store: Handle,
        operation: *const c_char,
        detail: *const c_char,
        code: i32,
    );
    fn sqlite3_errmsg(connection: Raw) -> *const c_char;
    fn sqlite3_errstr(code: i32) -> *const c_char;
    fn coffee_sql_discard(store: Handle);
    pub(super) fn coffee_sql_error(store: Handle, message: *const c_char);
}

pub(in crate::storage) struct Store {
    task: Handle,
    owner: Handle,
}

impl Store {
    fn access(&mut self, f: impl FnOnce(Raw) -> i32) -> i32 {
        DB.access(self.task, self.owner, |s| {
            s.connection().map(|p| f(p.as_ptr()))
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
        self.record(operation, code);
        if crate::storage::database::fatal(code) {
            super::cleanup(self.task, self.owner, false);
        }
        code
    }
    pub(in crate::storage) fn autocommit(&mut self) -> bool {
        self.access(|db| unsafe { sqlite3_get_autocommit(db) }) == 1
    }
    pub(in crate::storage) fn advance(
        &mut self,
        request: u8,
        op: u8,
        code: &mut i32,
        receipt: i32,
        autocommit: bool,
    ) -> Option<u8> {
        DB.access(self.task, self.owner, |s| {
            s.transaction(request, op, code, receipt, autocommit)
        })
    }
    pub(in crate::storage) fn record(&mut self, operation: &CStr, code: i32) {
        // Copy the driver diagnostic under the same loan. Another
        // operation could replace the connection's error string.
        DB.access(self.task, self.owner, |s| unsafe {
            let message = match s.connection() {
                Some(db) => sqlite3_errmsg(db.as_ptr()),
                None => sqlite3_errstr(code),
            };
            coffee_sql_message(self.owner, operation.as_ptr(), message, code);
        });
    }
    pub(in crate::storage) fn discard(&mut self) {
        unsafe { coffee_sql_discard(self.owner) }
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
unsafe extern "C" fn coffee_db_failed(
    task: Handle,
    owner: Handle,
    operation: *const c_char,
    code: i32,
) -> i32 {
    // All operations are terminated names supplied by storage, never by SQLite.
    Store { task, owner }.failed(unsafe { CStr::from_ptr(operation) }, code)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_transaction(
    task: Handle,
    owner: Handle,
    request: u8,
    code: i32,
) -> i32 {
    Store { task, owner }.transaction(request, code)
}
