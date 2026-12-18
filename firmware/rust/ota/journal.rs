//! The storage turn has the only mutable journal loan. Selection uses
//! both slots and every commit writes the inactive slot before publication.
#![forbid(unsafe_code)]
use super::{
    MAIN_CONFIRMING, Outcome, PERSIST, ROLLBACK_CONFIRMING, Step, Transaction, confirm,
    record::{Id, Record, coffee_ota_record_valid, coffee_ota_untracked_boot_decision, valid_id},
    staging::{Path, Paths},
    update,
    update_adapter::slot::{self as io, Boot, Main, locked},
    usb::worker::Result,
};
use crate::snapshots::UpdateRequest as Request;
use core::ffi::CStr;

const FIRST: &CStr = c"/sd/coffee-ota/journal.0";
const SECOND: &CStr = c"/sd/coffee-ota/journal.1";

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Diagnostic {
    report: [u32; 7],
    slot: u8,
}

#[derive(Clone, Copy)]
pub(super) struct Journal {
    pub(super) paths: Paths,
    pub(super) backup: Path,
    records: [Record; 2],
    diag: Diagnostic,
    active: u8,
    available: bool,
    message: [u8; 96],
    pub(super) metadata: [u32; 96],
}

impl Journal {
    #[inline(never)]
    pub(super) fn load(&mut self) {
        self.available =
            io::load(FIRST, SECOND, &mut self.records, &mut self.diag) && self.diag.slot < 2;
        self.active = if self.available { self.diag.slot } else { 0 };
        if let Some(record) = self.current() {
            locked(|s| s.journal(record, true));
        }
    }

    pub(super) fn current(&self) -> Option<&Record> {
        if self.available {
            self.records.get(usize::from(self.active))
        } else {
            None
        }
    }

    pub(super) fn untracked(&self) -> Result {
        let present = io::present(FIRST) || io::present(SECOND);
        if coffee_ota_untracked_boot_decision(present, self.current()) != 0 {
            Err(c"OTA journal requires boot verification but otadata is absent")
        } else {
            Ok(())
        }
    }

    #[inline(never)]
    pub(super) fn prepare(&mut self, req: &Request, bytes: u32, digest: &Id) -> Result {
        let bad = c"OTA identities could not be journaled";
        let running = io::identity().ok_or(bad)?;
        let generation = self
            .current()
            .map_or(1, |r| r.generation().wrapping_add(1).max(1));
        let record = &mut self.records[0];
        if !record.start(
            generation,
            &req.transaction_id,
            running,
            &req.release_id,
            req.size_bytes,
            &req.sha256,
        ) || !record.backup(bytes, digest)
        {
            return Err(bad);
        }
        Ok(())
    }

    pub(super) fn commit_backup(&mut self) -> bool {
        persist(&mut self.active, &self.records[0])
    }

    #[inline(never)]
    fn confirm(&mut self, id: &Id, main: &Main) -> bool {
        if !valid_id(id) {
            return false;
        }
        let [a, b] = &mut self.records;
        let (current, next) = if self.active == 0 { (a, b) } else { (b, a) };
        let plan = confirm(
            current.phase,
            id == &current.candidate,
            id == &current.previous,
        );
        let mut transaction = Transaction { plan, cursor: 0 };
        let mut success = true;
        for _ in 0..=8 {
            let effect = transaction.advance(current, next, success);
            success = if effect == PERSIST {
                persist(&mut self.active, next)
            } else if effect == Step::MarkValid as i32 {
                match main.state() {
                    Boot::Valid => true,
                    Boot::Pending => io::mark_valid(),
                    _ => false,
                }
            } else {
                return effect == Outcome::Done as i32 || effect == Outcome::DoneRestored as i32;
            };
            if !success {
                return false;
            }
        }
        false
    }
}

#[inline(never)]
fn persist(active: &mut u8, record: &Record) -> bool {
    let next = *active ^ 1;
    let path = if next == 0 { FIRST } else { SECOND };
    if !coffee_ota_record_valid(Some(record)) || !io::persist_sd(path, record) {
        return false;
    }
    *active = next;
    locked(|s| s.journal(record, false));
    true
}

#[inline(never)]
pub(super) fn healthy(req: &Request, j: &mut Journal) {
    io::operation(c"ota-confirm", false);
    io::operation(c"ota-confirm-running", true);
    let fail = |error| io::publish_job(req.job_id, 3, Some(error));
    let unknown = c"cannot inspect pending image state";
    let Some(main) = Main::current() else {
        return fail(unknown);
    };
    let state = main.state();
    if state == Boot::Error {
        return fail(unknown);
    }
    j.load();
    if state == Boot::Untracked {
        if let Err(message) = j.untracked() {
            return fail(message);
        }
    } else if state == Boot::Pending
        || (state == Boot::Valid
            && j.current()
                .is_some_and(|r| matches!(r.phase, MAIN_CONFIRMING | ROLLBACK_CONFIRMING)))
    {
        if !j.available {
            io::describe(&j.diag, &mut j.message);
            locked(|s| s.state(update::STAGED, &j.message));
            io::fail_job(req.job_id, &j.message);
            return;
        }
        locked(|s| s.state(update::STAGED, &[]));
        io::operation(c"ota-confirm-transaction", true);
        if !j.confirm(&req.release_id, &main) {
            let error = c"boot confirmation transaction failed";
            locked(|s| s.state(update::STAGED, error.to_bytes()));
            return fail(error);
        }
        locked(|s| s.state(update::CONFIRMED, &[]));
    }
    io::publish_job(req.job_id, 2, None);
}
