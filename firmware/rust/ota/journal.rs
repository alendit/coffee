//! The storage turn has the only mutable journal loan. Selection uses
//! both slots and every commit writes the inactive slot before publication.
#![forbid(unsafe_code)]
use super::{
    MAIN_CONFIRMING, Outcome, ROLLBACK_CONFIRMING, Step, confirm,
    record::{Id, Record, coffee_ota_untracked_boot_decision, valid_id},
    staging::{Path, Paths},
    update,
    update_adapter::slot::{self as io, Boot, Main, locked},
    usb::worker::Result,
};
use crate::snapshots::UpdateRequest as Request;
use core::ffi::CStr;

use super::media::{self, Active, Diagnostic, FIRST, SECOND};

#[derive(Clone, Copy)]
pub(super) struct Journal {
    pub(super) paths: Paths,
    pub(super) backup: Path,
    records: [Record; 2],
    readback: Record,
    diag: Diagnostic,
    active: Active,
    message: [u8; 96],
    pub(super) copy_digest: Id,
    pub(super) metadata: [u32; 96],
}

impl Journal {
    #[inline(never)]
    pub(super) fn load(&mut self) {
        self.active = media::load(FIRST, SECOND, &mut self.records, &mut self.diag);
        if let Some(record) = self.current() {
            locked(|s| s.journal(record, true));
        }
    }

    pub(super) fn current(&self) -> Option<&Record> {
        match self.active {
            Active::Absent => None,
            Active::First => Some(&self.records[0]),
            Active::Second => Some(&self.records[1]),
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
    pub(super) fn prepare(&mut self, req: &Request, bytes: u32) -> Result {
        let bad = c"OTA identities could not be journaled";
        let running = io::identity().ok_or(bad)?;
        let generation = self
            .current()
            .map_or(1, |r| r.generation().wrapping_add(1).max(1));
        let record = &mut self.records[self.active.staging()];
        if !record.start(
            generation,
            &req.transaction_id,
            running,
            &req.release_id,
            req.size_bytes,
            &req.sha256,
        ) || !record.backup(bytes, &self.copy_digest)
        {
            return Err(bad);
        }
        Ok(())
    }

    pub(super) fn commit_backup(&mut self) -> bool {
        let slot = self.active.staging();
        persist(&mut self.active, &mut self.readback, &self.records[slot])
    }

    #[inline(never)]
    fn confirm(&mut self, id: &Id, main: &Main) -> bool {
        if !valid_id(id) {
            return false;
        }
        let [a, b] = &mut self.records;
        let (current, next) = if self.active == Active::First {
            (a, b)
        } else {
            (b, a)
        };
        let plan = confirm(
            current.phase,
            id == &current.candidate,
            id == &current.previous,
        );
        let outcome = plan.execute(current, next, |step, record| match step {
            Step::MarkValid => match main.state() {
                Boot::Valid => true,
                Boot::Pending => io::mark_valid(),
                _ => false,
            },
            Step::Confirming
            | Step::RollbackConfirming
            | Step::Confirmed
            | Step::RollbackConfirmed => persist(&mut self.active, &mut self.readback, record),
            _ => false,
        });
        outcome == Outcome::Done as i32 || outcome == Outcome::DoneRestored as i32
    }
}

#[inline(never)]
fn persist(active: &mut Active, check: &mut Record, record: &Record) -> bool {
    if active.commit(record, check).is_err() {
        return false;
    }
    locked(|s| s.journal(record, false));
    true
}

#[inline(never)]
pub(super) fn healthy<'a>(req: &Request, j: &'a mut Journal) -> core::result::Result<(), &'a CStr> {
    io::operation(c"ota-confirm", false);
    io::operation(c"ota-confirm-running", true);
    let unknown = c"cannot inspect pending image state";
    let Some(main) = Main::current() else {
        return Err(unknown);
    };
    let state = main.state();
    if state == Boot::Error {
        return Err(unknown);
    }
    j.load();
    if state == Boot::Untracked {
        j.untracked()?;
    } else if state == Boot::Pending
        || (state == Boot::Valid
            && j.current()
                .is_some_and(|r| matches!(r.phase, MAIN_CONFIRMING | ROLLBACK_CONFIRMING)))
    {
        if j.active == Active::Absent {
            j.diag.describe(io::metrics(), &mut j.message);
            let reason = io::terminated(&mut j.message);
            locked(|s| s.state(update::STAGED, reason.to_bytes()));
            return Err(reason);
        }
        locked(|s| s.state(update::STAGED, &[]));
        io::operation(c"ota-confirm-transaction", true);
        if !j.confirm(&req.release_id, &main) {
            let error = c"boot confirmation transaction failed";
            locked(|s| s.state(update::STAGED, error.to_bytes()));
            return Err(error);
        }
        locked(|s| s.state(update::CONFIRMED, &[]));
    }
    Ok(())
}
