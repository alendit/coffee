//! A client can request opening a store, but cannot supply an existing
//! SQLite handle or choose an allocator, VFS, migration or recovery policy.
#![forbid(unsafe_code)]
use super::{CORRUPT, Store, apply, result};
use crate::storage::database::FLUSH;
use core::ffi::CStr;

const BUSY: i32 = 5;
const NOMEM: i32 = 7;
const CANTOPEN: i32 = 14;

pub(in crate::storage) enum File {
    Missing,
    Empty,
    Present,
    Unreadable,
}
pub(in crate::storage) struct Cache {
    pub slot: i32,
    pub count: i32,
    pub bytes: i32,
}

impl Cache {
    pub(in crate::storage) fn layout(heap: i32, header: i32) -> Option<Self> {
        // A 4096-byte page plus the header rounds up to 8192 in memsys5.
        // Give the page cache exact slots in two fifths of the PSRAM lease.
        if header < 0 || heap <= 0 {
            return None;
        }
        let slot = header.checked_add(4096 + 7)? & !7;
        let count = heap.checked_mul(2)? / 5 / slot;
        Some(Self {
            slot,
            count,
            bytes: slot * count,
        })
    }
}

impl Store {
    fn inspect<'a>(&mut self, path: Option<&'a CStr>) -> Result<(&'a CStr, bool), i32> {
        let Some(path) = path.filter(|p| !p.to_bytes().iter().any(|b| *b < 32 || *b == 127)) else {
            return Err(self.error(c"database path is invalid or too long", CANTOPEN));
        };
        match self.file(path) {
            File::Present => Ok((path, true)),
            File::Missing => Ok((path, false)),
            File::Empty => Err(self.error(
                c"existing SQLite database is empty; refusing recreation",
                CORRUPT,
            )),
            File::Unreadable => {
                Err(self.error(c"could not inspect SQLite database path", CANTOPEN))
            }
        }
    }

    fn connect(&mut self, path: &CStr, existed: bool) -> Result<(), i32> {
        let init = self.initialize();
        if init != 0 {
            self.record(c"initialize SQLite", init);
            return Err(init);
        }
        let registered = self.register_vfs();
        if registered != 0 {
            self.record(c"register SQLite VFS", registered);
            return Err(registered);
        }
        let opened = self.open_file(path, !existed);
        if opened != 0 {
            self.record(c"open SQLite database", opened);
            return Err(opened);
        }
        result(self.configure_connection())?;
        let lookaside = self.lookaside(128, 32);
        self.check(lookaside, c"configure SQLite lookaside")?;
        self.limits(8192, 8192, 8, 10000);
        self.execute(c"PRAGMA cache_size=64;", c"bound SQLite page cache")?;
        self.execute(
            c"PRAGMA locking_mode=EXCLUSIVE;",
            c"set exclusive SQLite locking before recovery",
        )?;
        apply(self, existed)
    }

    pub(in crate::storage) fn close(&mut self) {
        if self.connected() {
            let _ = self.transaction(FLUSH, 0);
        }
        self.drain();
    }

    #[inline(never)]
    pub(in crate::storage) fn open(&mut self, path: Option<&CStr>) -> i32 {
        if self.retry() {
            self.drain();
        }
        if !self.claim() {
            return BUSY;
        }
        self.reset_status();
        let (path, existed) = match self.inspect(path) {
            Ok(valid) => valid,
            Err(rc) => {
                self.release();
                return rc;
            }
        };
        if !self.reserve_heap() {
            self.error(c"SQLite PSRAM heap allocation failed", NOMEM);
            self.release();
            return NOMEM;
        }
        if let Err(code) = self.connect(path, existed) {
            if !self.has_error() {
                self.record(c"configure or migrate database", code);
            }
            self.close();
            return code;
        }
        // Failure to obtain staging memory leaves existing history readable.
        if !self.allocate_stage() {
            self.error(c"shot staging PSRAM allocation failed", NOMEM);
            self.ready();
            return 0;
        }
        if let Err(code) = self
            .execute(PENDING, c"create TEMP shot readings tables")
            .and_then(|_| result(self.prepare_stage()))
        {
            self.close();
            return code;
        }
        self.reset_status();
        self.ready();
        0
    }
}

const PENDING: &CStr = c"CREATE TEMP TABLE coffee_pending_samples AS \
    SELECT *,CAST(0 AS INTEGER) AS event_sequence FROM main.shot_samples WHERE 0;\
    CREATE TEMP TABLE coffee_pending_heat(shot_id TEXT,event_sequence INTEGER, \
    at_us INTEGER,quality_flags INTEGER,invalidate_all INTEGER);\
    CREATE UNIQUE INDEX temp.coffee_pending_samples_key \
    ON coffee_pending_samples(shot_id,sample_index);\
    CREATE TEMP TABLE coffee_pending_thermal_samples AS \
    SELECT * FROM main.shot_thermal_samples WHERE 0;\
    CREATE UNIQUE INDEX temp.coffee_pending_thermal_samples_key \
    ON coffee_pending_thermal_samples(shot_id,trace_index);\
    CREATE TEMP TABLE coffee_pending_scale_events AS \
    SELECT * FROM main.shot_scale_events WHERE 0;\
    CREATE TEMP TABLE coffee_pending_pressure_events AS \
    SELECT * FROM main.shot_pressure_events WHERE 0;";
