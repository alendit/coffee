//! Only the storage owner can create, recover or upgrade a database.
//! Each committed version remains a valid starting point after reset.
#![forbid(unsafe_code)]

use super::{
    database::{ABORT, BEGIN, COMMIT},
    sqlite_adapter::Store,
};
use core::ffi::CStr;
mod migrations;
pub(super) mod startup;

struct Query {
    operation: &'static CStr,
    sql: &'static CStr,
}

const ERROR: i32 = 1;
const CORRUPT: i32 = 11;
const FULL: i32 = 13;
const SCHEMA: i32 = 17;
const APPLICATION: i32 = 1129270854; // COFF
const CURRENT: i32 = migrations::STEPS.len() as i32 + 1;

fn result(rc: i32) -> Result<(), i32> {
    if rc == 0 { Ok(()) } else { Err(rc) }
}
impl Store {
    fn check(&mut self, rc: i32, operation: &CStr) -> Result<(), i32> {
        result(rc).map_err(|code| self.failed(operation, code))
    }
    fn execute(&mut self, sql: &CStr, operation: &CStr) -> Result<(), i32> {
        let rc = self.exec(sql);
        self.check(rc, operation)
    }
    fn read(&mut self, sql: &CStr) -> Result<i32, i32> {
        let mut value = 0;
        let rc = self.integer(sql, ERROR, &mut value);
        self.check(rc, c"read database setting")?;
        Ok(value)
    }
    fn expect(&mut self, sql: &CStr, expected: &CStr, operation: &CStr) -> Result<(), i32> {
        let rc = self.text(sql, ERROR, |value| {
            if value == expected.to_bytes() {
                0
            } else {
                ERROR
            }
        });
        self.check(rc, operation)
    }
    fn integrity(&mut self) -> Result<(), i32> {
        let mut detail = [0u8; 128];
        let rc = self.text(c"PRAGMA quick_check(1)", CORRUPT, |value| {
            if value == b"ok" {
                return 0;
            }
            let message = b"database integrity check: ".iter().chain(value);
            for (to, from) in detail.iter_mut().take(127).zip(message) {
                *to = *from;
            }
            CORRUPT
        });
        let status = self.check(rc, c"check database integrity");
        if detail[0] != 0 {
            self.detail(&detail);
        }
        status
    }
    fn configure(&mut self) -> Result<(), i32> {
        self.execute(
            c"PRAGMA locking_mode=EXCLUSIVE;",
            c"set exclusive SQLite locking",
        )?;
        self.expect(
            c"PRAGMA locking_mode",
            c"exclusive",
            c"verify exclusive SQLite locking",
        )?;
        self.execute(c"PRAGMA foreign_keys=ON;PRAGMA temp_store=MEMORY;PRAGMA mmap_size=0;PRAGMA synchronous=NORMAL;PRAGMA journal_mode=PERSIST;",c"set SQLite durability and bounds")?;
        self.expect(
            c"PRAGMA journal_mode",
            c"persist",
            c"verify persistent journal",
        )?;
        for (sql, expected, message) in [
            (
                c"PRAGMA synchronous",
                1,
                c"SQLite synchronous setting is not NORMAL",
            ),
            (
                c"PRAGMA foreign_keys",
                1,
                c"SQLite foreign keys are disabled",
            ),
            (
                c"PRAGMA temp_store",
                2,
                c"SQLite temporary storage is not in memory",
            ),
        ] {
            if self.read(sql)? != expected {
                return Err(self.error(message, ERROR));
            }
        }
        // 256 MiB at the firmware page size.
        if self.read(c"PRAGMA max_page_count=65536")? > 65536 {
            return Err(self.error(c"SQLite database exceeds configured size bound", FULL));
        }
        Ok(())
    }
    fn migrate(&mut self, queries: &[Query]) -> Result<(), i32> {
        result(self.transaction(BEGIN, 0))?;
        for q in queries {
            if let Err(code) = self.execute(q.sql, q.operation) {
                return result(self.transaction(ABORT, code));
            }
        }
        result(self.transaction(COMMIT, 0))
    }
}

pub(super) fn apply(store: &mut Store, existed: bool) -> Result<(), i32> {
    store.expect(
        c"PRAGMA locking_mode",
        c"exclusive",
        c"verify database setting",
    )?;
    let application = store.read(c"PRAGMA application_id")?;
    let mut version = store.read(c"PRAGMA user_version")?;
    if version > CURRENT {
        return Err(store.error(c"database schema is newer than this firmware", SCHEMA));
    }
    let mut fresh = application == 0 && version == 0;
    // A previous boot can leave a valid but uninitialized file. Never
    // recreate a foreign schema or scan all samples on an ordinary boot.
    if fresh && existed {
        store.integrity()?;
        let mut count = -1;
        let rc = store.integer(
            c"SELECT count(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%'",
            CORRUPT,
            &mut count,
        );
        store.check(rc, c"inspect empty schema")?;
        fresh = count == 0;
    }
    if !fresh && (!existed || application != APPLICATION || version < 1) {
        return Err(store.error(c"database is corrupt or has an unsupported schema", CORRUPT));
    }
    store.configure()?;
    if fresh {
        store.migrate(migrations::INITIAL)?;
        version = 6;
    }
    for step in migrations::STEPS.iter().skip(version as usize - 1) {
        store.migrate(step)?;
    }
    // Older v24 databases have the same version but lack the two
    // diagnostic columns. Resolve the name against main during prepare.
    // LIMIT 0 leaves recordings untouched, even on a large database.
    match store.exec(c"SELECT i2c_operation FROM main.shot_pressure_events LIMIT 0") {
        ERROR => store.migrate(migrations::PRESSURE)?,
        rc => result(rc)?,
    }
    store.execute(c"DELETE FROM shot_thermal_samples WHERE NOT EXISTS(SELECT 1 FROM shots WHERE shots.id=shot_thermal_samples.shot_id)",c"remove interrupted provisional thermal traces")?;
    if fresh {
        store.integrity()?;
    }
    store.migrate(&[Query{
        sql:c"UPDATE shots SET status=4,end_monotonic_us=NULL,quality_flags=quality_flags|64 WHERE status=1;UPDATE shots SET scale_tail_reason=7 WHERE scale_tail_reason=2",
        operation:c"mark prior active shots interrupted",
    }])
}
