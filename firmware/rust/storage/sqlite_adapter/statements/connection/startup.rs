//! Synchronous platform and SQLite calls. The only exported storage
//! identity is the caller's status record. Driver pointers stay in Session.
use super::{CStr, DB, Handle, MISUSE, Raw, Store, c_char, null_mut};
use crate::storage::{
    schema::startup::{Cache, File},
    sqlite_adapter,
};
use core::ptr::NonNull;

#[repr(C)]
struct Status {
    ready: u8,
    error: [u8; 128],
}

unsafe extern "C" {
    fn coffee_sql_file(path: *const c_char) -> i32;
    fn coffee_sql_heap(bytes: &mut i32) -> Handle;
    fn coffee_sql_stage() -> Handle;
    fn coffee_sql_prepare_stage(owner: Handle, scratch: NonNull<core::ffi::c_void>) -> i32;
    fn coffee_sqlite_vfs_register() -> i32;
    fn sqlite3_config(op: i32, ...) -> i32;
    fn sqlite3_initialize() -> i32;
    fn sqlite3_open_v2(path: *const c_char, db: &mut Raw, flags: i32, vfs: *const c_char) -> i32;
    fn sqlite3_db_config(db: Raw, op: i32, ...) -> i32;
    fn sqlite3_limit(db: Raw, kind: i32, limit: i32) -> i32;
    fn sqlite3_extended_result_codes(db: Raw, enable: i32) -> i32;
    fn sqlite3_busy_timeout(db: Raw, ms: i32) -> i32;
    fn sqlite3_changes(db: Raw) -> i32;
    fn sqlite3_extended_errcode(db: Raw) -> i32;
}

// SQLite's public C ABI. Pass integers at C int width and use typed null
// pointers for the optional outputs in the two variadic APIs.
const PAGECACHE: i32 = 7;
const HEAP: i32 = 8;
const MEMSTATUS: i32 = 9;
const PCACHE_HDRSZ: i32 = 24;
const LOOKASIDE: i32 = 1001;
const ENABLE_QPSG: i32 = 1007;
const DEFENSIVE: i32 = 1010;
const TRUSTED_SCHEMA: i32 = 1017;
const READWRITE: i32 = 2;
const CREATE: i32 = 4;

impl Store {
    pub(in crate::storage) fn claim(&mut self) -> bool {
        sqlite_adapter::claim(self.task, self.owner)
    }
    pub(in crate::storage) fn release(&mut self) {
        sqlite_adapter::release(self.task, self.owner)
    }
    pub(in crate::storage) fn drain(&mut self) {
        super::super::cleanup(self.task, self.owner, false);
    }
    pub(in crate::storage) fn retry(&self) -> bool {
        DB.access(self.task, self.owner, |s| s.retry()) == Some(true)
    }
    pub(in crate::storage) fn connected(&self) -> bool {
        DB.access(self.task, self.owner, |s| s.connection().is_some()) == Some(true)
    }
    fn status<T>(&mut self, write: impl FnOnce(&mut Status) -> T) -> Option<T> {
        let mut status = self.owner?.cast::<Status>();
        // SAFETY: the C status object remains valid until release. A
        // foreign task or a recursive call cannot enter the closure.
        DB.access(self.task, self.owner, |_| write(unsafe { status.as_mut() }))
    }
    pub(in crate::storage) fn reset_status(&mut self) {
        // The first open can receive uninitialized C storage. Initialize
        // all bytes before ever constructing a Rust reference to it.
        if let Some(owner) = self.owner {
            DB.access(self.task, self.owner, |_| unsafe {
                owner.cast::<Status>().as_ptr().write_bytes(0, 1)
            });
        }
    }
    pub(in crate::storage) fn has_error(&mut self) -> bool {
        self.status(|s| s.error[0] != 0).unwrap_or(true)
    }
    pub(in crate::storage) fn ready(&mut self) {
        self.status(|s| s.ready = 1);
    }
    pub(in crate::storage) fn file(&self, path: &CStr) -> File {
        match unsafe { coffee_sql_file(path.as_ptr()) } {
            0 => File::Missing,
            1 => File::Present,
            2 => File::Empty,
            _ => File::Unreadable,
        }
    }
    pub(in crate::storage) fn reserve_heap(&mut self) -> bool {
        DB.access(self.task, self.owner, |s| {
            let mut size = 0;
            let Some(memory) = (unsafe { coffee_sql_heap(&mut size) }) else {
                return false;
            };
            if s.reserve(memory, size) {
                return true;
            }
            unsafe { super::super::coffee_sql_free(memory.as_ptr(), true) };
            false
        }) == Some(true)
    }
    pub(in crate::storage) fn initialize(&mut self) -> i32 {
        DB.access(self.task, self.owner, |s| {
            let Some((memory, size)) = s.initializing() else {
                return MISUSE;
            };
            let mut header = 0i32;
            // SAFETY: cache slots and memsys5 occupy disjoint parts of
            // this allocation until sqlite3_shutdown has succeeded.
            unsafe {
                let mut rc = sqlite3_config(PCACHE_HDRSZ, &raw mut header);
                if rc != 0 {
                    return rc;
                }
                let Some(cache) = Cache::layout(size, header) else {
                    return 7;
                };
                let base = memory.as_ptr();
                rc = sqlite3_config(PAGECACHE, base, cache.slot, cache.count);
                if rc == 0 {
                    rc = sqlite3_config(
                        HEAP,
                        base.byte_add(cache.bytes as usize),
                        size - cache.bytes,
                        8i32,
                    );
                }
                if rc == 0 {
                    rc = sqlite3_config(MEMSTATUS, 0i32);
                }
                if rc == 0 {
                    rc = sqlite3_initialize();
                }
                rc
            }
        })
        .unwrap_or(MISUSE)
    }
    pub(in crate::storage) fn register_vfs(&mut self) -> i32 {
        DB.access(self.task, self.owner, |_| unsafe {
            coffee_sqlite_vfs_register()
        })
        .unwrap_or(MISUSE)
    }
    pub(in crate::storage) fn open_file(&mut self, path: &CStr, create: bool) -> i32 {
        DB.access(self.task, self.owner, |s| {
            if s.initializing().is_none() {
                return MISUSE;
            }
            let mut db = null_mut();
            let flags = READWRITE | if create { CREATE } else { 0 };
            let rc = unsafe { sqlite3_open_v2(path.as_ptr(), &mut db, flags, c"coffee".as_ptr()) };
            // Even a failed open may produce a handle requiring close.
            if !s.attach(NonNull::new(db)) {
                return MISUSE;
            }
            rc
        })
        .unwrap_or(MISUSE)
    }
    pub(in crate::storage) fn configure_connection(&mut self) -> i32 {
        self.access(|db| unsafe {
            sqlite3_extended_result_codes(db, 1);
            // Do not recompile cached queries as bound values change.
            for (op, enable) in [(DEFENSIVE, 1i32), (TRUSTED_SCHEMA, 0), (ENABLE_QPSG, 1)] {
                let rc = sqlite3_db_config(db, op, enable, null_mut::<i32>());
                if rc != 0 {
                    return rc;
                }
            }
            0
        })
    }
    pub(in crate::storage) fn lookaside(&mut self, bytes: i32, slots: i32) -> i32 {
        self.access(|db| unsafe {
            sqlite3_db_config(db, LOOKASIDE, null_mut::<u8>(), bytes, slots)
        })
    }
    pub(in crate::storage) fn limits(
        &mut self,
        length: i32,
        sql: i32,
        compound: i32,
        operations: i32,
    ) {
        self.access(|db| unsafe {
            for (id, value) in [(0, length), (1, sql), (4, compound), (5, operations)] {
                sqlite3_limit(db, id, value);
            }
            sqlite3_busy_timeout(db, 0)
        });
    }
    pub(in crate::storage) fn allocate_stage(&mut self) -> bool {
        DB.access(self.task, self.owner, |s| {
            let Some(stage) = (unsafe { coffee_sql_stage() }) else {
                return false;
            };
            if s.install_stage(stage) {
                return true;
            }
            unsafe { super::super::coffee_sql_free(stage.as_ptr(), false) };
            false
        }) == Some(true)
    }
    pub(in crate::storage) fn prepare_stage(&mut self) -> i32 {
        // Preparation borrows each statement individually. Never hold the
        // session while entering the staging query adapter.
        let stage = DB.access(self.task, self.owner, |s| s.scratch()).flatten();
        let Some(stage) = stage else { return MISUSE };
        unsafe { coffee_sql_prepare_stage(self.owner, stage) }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_open(
    task: Handle,
    owner: Handle,
    path: *const c_char,
    bytes: usize,
) -> i32 {
    if owner.is_none() || path.is_null() || bytes == 0 || unsafe { *path.cast::<u8>() } != b'/' {
        return MISUSE;
    }
    // SAFETY: bytes is strnlen(path, 512) from the synchronous adapter.
    // A shorter result identifies the first terminator within that buffer.
    let path = (bytes < 512).then(|| unsafe {
        CStr::from_bytes_with_nul_unchecked(core::slice::from_raw_parts(path.cast(), bytes + 1))
    });
    Store { task, owner }.open(path)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_close(task: Handle, owner: Handle) {
    Store { task, owner }.close()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_connected(task: Handle, owner: Handle) -> bool {
    Store { task, owner }.connected()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_changes(task: Handle, owner: Handle) -> i32 {
    DB.access(task, owner, |s| {
        s.connection()
            .map(|p| unsafe { sqlite3_changes(p.as_ptr()) })
    })
    .flatten()
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_extended_error(task: Handle, owner: Handle, fallback: i32) -> i32 {
    let code = DB
        .access(task, owner, |s| {
            s.connection()
                .map(|p| unsafe { sqlite3_extended_errcode(p.as_ptr()) })
        })
        .flatten()
        .unwrap_or(0);
    if code == 0 { fallback } else { code }
}
