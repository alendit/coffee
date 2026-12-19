//! Opening a database is only the first step. Restore the selected recipe
//! and its program together before publishing optional learned corrections.
//! Retry passes use the same path without repeating the boot diagnostics.
#![forbid(unsafe_code)]
use super::{
    corrections_adapter as learning,
    request_adapter::{Scratch, now, restore as io},
    sqlite_adapter::Store,
};
use core::ffi::CStr;

fn message<'a>(out: &'a mut [u8; 64], prefix: &[u8], code: i32, suffix: &[u8]) -> &'a CStr {
    let mut digits = [0; 10];
    let mut value = code.unsigned_abs();
    let mut count = 0;
    for digit in digits.iter_mut().rev() {
        *digit = b'0' + (value % 10) as u8;
        count += 1;
        value /= 10;
        if value == 0 {
            break;
        }
    }
    let bytes = prefix
        .iter()
        .chain((code < 0).then_some(&b'-'))
        .chain(digits.iter().skip(10 - count))
        .chain(suffix);
    for (to, from) in out.iter_mut().take(63).zip(bytes) {
        *to = *from;
    }
    io::terminated(out)
}

pub(super) struct Startup {
    pub(super) initial: bool,
}
impl Startup {
    fn mark(&self, stage: &'static CStr, status: &'static CStr, error: Option<&CStr>) {
        if self.initial {
            io::checkpoint(stage, status, error)
        }
    }

    fn unavailable(&self, error: &CStr, retry: &mut u64) -> bool {
        io::health(2, Some(error));
        learning::load_stop(Err(error));
        learning::load_temperature(Err(error));
        *retry = now().wrapping_add(5_000_000);
        false
    }

    pub(super) fn start(
        &self,
        db: &mut Store,
        path: &CStr,
        retry: &mut u64,
        arena: &mut io::Arena,
    ) -> bool {
        if db.available() {
            return true;
        }
        self.mark(c"sqlite_directory_enter", c"enter", None);
        let rc = io::directory();
        if rc != 0 {
            let mut out = [0; 64];
            let error = message(&mut out, b"database directory: errno ", rc, b"");
            self.unavailable(error, retry);
            self.mark(c"sqlite_directory_returned", c"degraded", Some(error));
            return false;
        }
        self.mark(c"sqlite_open_migration_enter", c"enter", None);
        if db.open((path.to_bytes().len() < 512).then_some(path)) != 0 {
            let error = db.diagnostic().unwrap_or(c"SQLite database open failed");
            self.mark(c"sqlite_open_migration_returned", c"degraded", Some(error));
            return self.unavailable(error, retry);
        }
        self.mark(c"sqlite_open_migration_returned", c"ok", None);
        self.mark(c"sqlite_selected_recipe_enter", c"enter", None);
        if let Err(code) = self.restore(db, &mut arena.scratch()) {
            let mut out = [0; 64];
            let error = message(&mut out, b"selected recipe read failed (", code, b")");
            db.error(error, code);
            db.close();
            let error = db.diagnostic().unwrap_or(error);
            self.unavailable(error, retry);
            self.mark(c"sqlite_selected_recipe_returned", c"degraded", Some(error));
            return false;
        }
        // An optional read may fail without preventing use of the store.
        // A fatal read invalidates the connection and must schedule a retry.
        if !db.available() {
            let error = db
                .diagnostic()
                .unwrap_or(c"learning state could not be loaded");
            self.unavailable(error, retry);
            self.mark(c"sqlite_store_ready", c"degraded", Some(error));
            return false;
        }
        *retry = 0;
        io::health(1, None);
        self.mark(c"sqlite_store_ready", c"ok", None);
        true
    }

    // Only a newly claimed connection can enter here. Each publication
    // ends the borrow of its view before we reuse the same PSRAM slot.
    #[inline(never)]
    fn restore(&self, db: &mut Store, scratch: &mut Scratch) -> Result<(), i32> {
        let (dest, program) = scratch.selection();
        let recipe = db.selection(dest, program)?;
        crate::pump::state::select_recipe(recipe, program);

        let stop = scratch.stop();
        learning::load_stop(match db.load_stop(stop) {
            Ok(()) => Ok(stop),
            Err(_) => Err(db
                .diagnostic()
                .unwrap_or(c"stop learning state could not be loaded")),
        });
        if !db.available() {
            // Preserve the fatal diagnostic instead of attempting a
            // statement against a connection that was just revoked.
            return Ok(());
        }
        let model = scratch.temperature();
        learning::load_temperature(match db.load_temperature(model) {
            Ok(()) => Ok(model),
            Err(_) => Err(db
                .diagnostic()
                .unwrap_or(c"temperature learning state could not be loaded")),
        });
        Ok(())
    }
}
