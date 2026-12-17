//! A prepared query and all of its bound values stay in the storage
//! session. The driver copies borrowed data synchronously. No borrowed
//! SQLite text, blob or column pointer leaves this adapter.
use super::super::*;
use super::{CStr, Store};
use crate::storage::{database::Statement, queries::Query};

type Result<T> = core::result::Result<T, i32>;
const TRANSIENT: *const c_void = core::ptr::without_provenance(usize::MAX);
const ROW: i32 = 100;
const DONE: i32 = 101;
const NOT_FOUND: i32 = 12;

#[cfg(not(target_arch = "xtensa"))]
unsafe extern "C" {
    fn coffee_sql_timing_begin(kind: u8) -> u64;
    fn coffee_sql_timing_end(kind: u8, start: u64);
}

fn check(code: i32) -> Result<()> {
    if code == 0 { Ok(()) } else { Err(code) }
}

pub(in crate::storage) struct Cursor<'db> {
    statement: Statement<'db>,
    error: i32,
    row: bool,
}

impl<'db> Cursor<'db> {
    fn driver(&self) -> Raw {
        self.statement.driver().as_ptr()
    }

    fn open(statement: Statement<'db>) -> Result<Self> {
        let ptr = statement.driver().as_ptr();
        // The last use consumed any previous step error.
        unsafe {
            sqlite3_reset(ptr);
            check(sqlite3_clear_bindings(ptr))?;
        }
        Ok(Self {
            statement,
            error: 0,
            row: false,
        })
    }

    fn finish<T>(&mut self, value: Result<T>) -> Result<T> {
        self.row = false;
        let reset = unsafe { sqlite3_reset(self.driver()) };
        let clear = unsafe { sqlite3_clear_bindings(self.driver()) };
        let result = value?;
        check(self.error)?;
        check(reset)?;
        check(clear)?;
        Ok(result)
    }

    fn bound(&mut self, code: i32) {
        if self.error == 0 {
            self.error = code;
        }
    }

    pub(in crate::storage) fn int(&mut self, index: i32, value: i64) {
        self.bound(unsafe { sqlite3_bind_int64(self.driver(), index, value) });
    }

    // Every use starts with cleared bindings. Leave absent fields NULL.
    pub(in crate::storage) fn optional(&mut self, index: i32, present: bool, value: i64) {
        if present {
            self.int(index, value);
        }
    }

    pub(in crate::storage) fn real(&mut self, index: i32, value: f32) {
        self.bound(unsafe { sqlite3_bind_double(self.driver(), index, f64::from(value)) });
    }

    pub(in crate::storage) fn text(&mut self, index: i32, value: &[u8]) {
        let Some(n) = value.iter().position(|&b| b == 0) else {
            self.bound(MISUSE);
            return;
        };
        let Ok(n) = i32::try_from(n) else {
            self.bound(MISUSE);
            return;
        };
        self.bound(unsafe {
            sqlite3_bind_text(self.driver(), index, value.as_ptr(), n, TRANSIENT)
        });
    }

    pub(in crate::storage) fn blob(&mut self, index: i32, value: &[u8]) {
        let Ok(n) = i32::try_from(value.len()) else {
            self.bound(MISUSE);
            return;
        };
        self.bound(unsafe {
            sqlite3_bind_blob(self.driver(), index, value.as_ptr().cast(), n, TRANSIENT)
        });
    }

    pub(in crate::storage) fn next(&mut self) -> Result<bool> {
        check(self.error)?;
        self.row = false;
        match unsafe { sqlite3_step(self.driver()) } {
            ROW => {
                self.row = true;
                Ok(true)
            }
            DONE => Ok(false),
            code => Err(code),
        }
    }

    pub(in crate::storage) fn column(&self, index: i32) -> i64 {
        if self.row {
            unsafe { sqlite3_column_int64(self.driver(), index) }
        } else {
            0
        }
    }
    pub(in crate::storage) fn number(&self, index: i32) -> f64 {
        if self.row {
            unsafe { sqlite3_column_double(self.driver(), index) }
        } else {
            0.0
        }
    }

    // Conversions invalidate SQLite column pointers. Borrow the entire
    // cursor mutably until the consumer has copied the data.
    pub(in crate::storage) fn bytes(&mut self, index: i32) -> &[u8] {
        if !self.row {
            return &[];
        }
        let p = unsafe { sqlite3_column_blob(self.driver(), index) };
        if p.is_null() {
            return &[];
        }
        let n = unsafe { sqlite3_column_bytes(self.driver(), index) };
        if n <= 0 {
            return &[];
        }
        unsafe { core::slice::from_raw_parts(p.cast(), n as usize) }
    }
    // Copy with the same bounded NUL-terminated projection as shot
    // history. Strict record readers also reject null or truncated data.
    pub(in crate::storage) fn copy_text(&mut self, index: i32, dest: &mut [u8]) -> bool {
        dest.fill(0);
        let Some((_, body)) = dest.split_last_mut() else {
            return false;
        };
        if !self.row {
            return false;
        }
        let p = unsafe { sqlite3_column_text(self.driver(), index) };
        if p.is_null() {
            return false;
        }
        let n = unsafe { sqlite3_column_bytes(self.driver(), index) };
        if n < 0 {
            return false;
        }
        let input = unsafe { core::slice::from_raw_parts(p, n as usize) };
        for (to, &from) in body.iter_mut().zip(input) {
            if from == 0 {
                return true;
            }
            *to = from;
        }
        input.get(body.len()).is_none_or(|&b| b == 0)
    }

    pub(in crate::storage) fn present(&self, index: i32) -> bool {
        self.row && unsafe { sqlite3_column_type(self.driver(), index) } != 5
    }
    pub(in crate::storage) fn write(&mut self) -> Result<()> {
        if self.next()? { Err(ROW) } else { Ok(()) }
    }
    pub(in crate::storage) fn insert(&mut self, _kind: u8) -> Result<()> {
        #[cfg(not(target_arch = "xtensa"))]
        let start = unsafe { coffee_sql_timing_begin(_kind) };
        let result = self.write();
        #[cfg(not(target_arch = "xtensa"))]
        unsafe {
            coffee_sql_timing_end(_kind, start)
        };
        result
    }
}

impl Store {
    pub(in crate::storage) fn prepare_cached(&mut self, query: Query, sql: &CStr) -> i32 {
        DB.access(self.task, self.owner, |s| {
            let Some(connection) = s.connection() else {
                return MISUSE;
            };
            let mut raw = null_mut();
            let rc = unsafe {
                sqlite3_prepare_v2(
                    connection.as_ptr(),
                    sql.as_ptr().cast(),
                    -1,
                    &mut raw,
                    null_mut(),
                )
            };
            if let Some(ptr) = NonNull::new(raw) {
                if rc == 0 && s.install(query, ptr) {
                    return 0;
                }
                unsafe {
                    sqlite3_finalize(raw);
                }
            }
            if rc == 0 { MISUSE } else { rc }
        })
        .unwrap_or(MISUSE)
    }

    fn checked<T>(&mut self, operation: &CStr, result: Option<Result<T>>) -> Result<T> {
        match result {
            None => Err(MISUSE),
            Some(Err(NOT_FOUND)) => Err(NOT_FOUND),
            Some(Err(code)) => Err(self.failed(operation, code)),
            Some(Ok(value)) => Ok(value),
        }
    }

    pub(in crate::storage) fn statement<T>(
        &mut self,
        sql: &CStr,
        prepare: &CStr,
        operation: &CStr,
        call: impl FnOnce(&mut Cursor<'_>) -> Result<T>,
    ) -> Result<T> {
        let mut label = prepare;
        let result = DB.access(self.task, self.owner, |s| {
            let connection = s.connection().ok_or(MISUSE)?;
            let mut raw = null_mut();
            // The session remains exclusively borrowed through finalization,
            // including on bind errors, early returns and failed VFS calls.
            let rc = unsafe {
                sqlite3_prepare_v2(
                    connection.as_ptr(),
                    sql.as_ptr().cast(),
                    -1,
                    &mut raw,
                    null_mut(),
                )
            };
            let Some(ptr) = NonNull::new(raw) else {
                return Err(if rc == 0 { MISUSE } else { rc });
            };
            let value = check(rc).and_then(|_| {
                label = operation;
                let mut cursor = Cursor {
                    statement: s.temporary(&ptr).ok_or(MISUSE)?,
                    error: 0,
                    row: false,
                };
                let result = call(&mut cursor)?;
                check(cursor.error)?;
                Ok(result)
            });
            let end = unsafe { sqlite3_finalize(raw) };
            let value = value?;
            check(end)?;
            Ok(value)
        });
        self.checked(label, result)
    }

    pub(in crate::storage) fn query<T>(
        &mut self,
        query: Query,
        operation: &CStr,
        call: impl FnOnce(&mut Cursor<'_>) -> Result<T>,
    ) -> Result<T> {
        let result = DB.access(self.task, self.owner, |s| {
            let mut cursor = Cursor::open(s.cached(query).ok_or(MISUSE)?)?;
            let result = call(&mut cursor);
            cursor.finish(result)
        });
        self.checked(operation, result)
    }

    // Both statements stay borrowed until the last correction has been
    // consumed. Never allow the UPDATE to reset the active SELECT.
    pub(in crate::storage) fn corrections(
        &mut self,
        operation: &CStr,
        call: impl FnOnce(&mut Cursor<'_>, &mut Cursor<'_>) -> Result<()>,
    ) -> Result<()> {
        let result = DB.access(self.task, self.owner, |s| {
            let mut read = Cursor::open(s.cached(Query::HeatRead).ok_or(MISUSE)?)?;
            let mut write = Cursor::open(s.cached(Query::HeatInvalidate).ok_or(MISUSE)?)?;
            let result = call(&mut read, &mut write);
            let result = write.finish(result);
            read.finish(result)
        });
        self.checked(operation, result)
    }
}

impl Cursor<'_> {
    pub(in crate::storage) fn repeat(&mut self) -> Result<()> {
        let result = self.write();
        self.finish(result)
    }
}

// Decode the recipe joined into a shot record before releasing its row.
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_stmt_recipe(
    task: Handle,
    ticket: u32,
    first: i32,
    out: &mut core::mem::MaybeUninit<crate::snapshots::Recipe>,
) {
    let recipe = out.write(crate::snapshots::Recipe::EMPTY);
    DB.with(task, |s| {
        if let Some(statement) = s.borrow(ticket) {
            let mut cursor = Cursor {
                statement,
                error: 0,
                row: true,
            };
            cursor.recipe(first, recipe);
        }
    });
}
