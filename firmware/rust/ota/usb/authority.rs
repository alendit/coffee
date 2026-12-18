//! The storage task publishes the NVS result once per load or durable
//! commit. Only an explicit absence permits the SD journal to take over.
#![forbid(unsafe_code)]
use super::{Authority, Confirmation, GOOD, Id, PENDING, READY, ROLLBACK, Slot};
use crate::ota::update::Update;
use crate::snapshots::{ReceiveStats, UpdateDiagnostics, UpdateRequest as Request};
use core::mem::MaybeUninit;

#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub(in crate::ota) enum Lookup {
    Error = -1,
    Corrupt = -2,
    Absent = 0,
    Present = 1,
}

pub(in crate::ota) struct Slots {
    state: Lookup,
    record: Authority,
    pub(in crate::ota) diagnostics: UpdateDiagnostics,
}

impl Slots {
    pub(in crate::ota) const EMPTY: Self = Self {
        state: Lookup::Error,
        record: Authority::EMPTY,
        diagnostics: UpdateDiagnostics::EMPTY,
    };

    // The NVS decoder has already checked the checksum and wire format.
    // Keep the lock to a single copy. A missing payload fails closed.
    pub(in crate::ota) fn load(&mut self, state: i32, record: Option<&Authority>) {
        match (state, record) {
            (1, Some(authority)) => self.publish(authority),
            _ => {
                self.state = match state {
                    0 => Lookup::Absent,
                    -2 => Lookup::Corrupt,
                    _ => Lookup::Error,
                };
                self.record = Authority::EMPTY;
            }
        }
    }

    pub(in crate::ota) fn publish(&mut self, record: &Authority) {
        self.record = *record;
        self.state = Lookup::Present;
    }

    pub(in crate::ota) fn absent(&self) -> bool {
        self.state == Lookup::Absent
    }

    pub(in crate::ota) fn present(&self) -> Option<&Authority> {
        (self.state == Lookup::Present).then_some(&self.record)
    }

    pub(in crate::ota) fn snapshot(&self, out: Option<&mut MaybeUninit<Authority>>) -> i32 {
        if let Some(out) = out {
            out.write(self.record);
        }
        self.state as i32
    }
}

impl Update {
    pub(in crate::ota) fn poll(
        &mut self,
        req: &mut Request,
        wait: u64,
        stats: Option<&mut ReceiveStats>,
        out: Option<&mut MaybeUninit<Authority>>,
    ) -> u8 {
        let state = self.usb.poll(req, wait, stats);
        if state == 2 {
            req.expected_generation = self.slots.record.generation();
            self.slots.snapshot(out);
        }
        state
    }
}

impl Authority {
    // Callers validate the record before borrowing this detached copy.
    pub(super) fn confirm(&mut self, release: &Id) -> Confirmation {
        use Confirmation::*;
        let good = release == &self.slots[self.good_index()].release;
        if matches!(self.state, GOOD | READY) && good {
            return Valid;
        }
        if self.generation() == u32::MAX {
            return Reject;
        }
        let action = match self.state {
            PENDING if self.fail_boot == 0 && release == &self.slots[self.alternate()].release => {
                self.good ^= 1;
                Promote
            }
            ROLLBACK if good => {
                self.slots[self.alternate()] = Slot::EMPTY;
                Rollback
            }
            _ => return Reject,
        };
        self.advance(GOOD);
        action
    }

    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn writable(&self) -> Option<&Id> {
        (matches!(self.state, GOOD | READY) && self.valid())
            .then_some(&self.slots[self.good_index()].release)
    }
}

#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(super) fn health(
    req: &Request,
    scratch: &mut crate::ota::update_adapter::slot::Scratch,
) -> super::worker::Result {
    use crate::ota::update_adapter::slot::{self as io, ImageState, Main};
    use Confirmation::*;
    io::operation(c"ota-confirm", false);
    let update = scratch
        .current()
        .ok_or(c"USB OTA POC lookup failed closed")?;
    if !update.valid() {
        return Err(c"USB OTA POC authority is unavailable");
    }
    let (_, state) = Main::inspect()?;
    if io::identity() != Some(&req.release_id) {
        return Err(c"health release does not match embedded runtime identity");
    }
    let action = update.confirm(&req.release_id);
    match (state, action) {
        (ImageState::Valid, Promote | Reject) => {
            return Err(c"healthy image is not the installed POC candidate");
        }
        (ImageState::Other, _) | (ImageState::Pending, Reject) => {
            return Err(c"pending image does not match USB OTA POC authority");
        }
        (_, Promote | Rollback) => {
            if !io::persist(update) {
                return Err(if state == ImageState::Valid {
                    c"cannot clear USB OTA POC rollback state"
                } else {
                    c"cannot durably promote healthy POC image"
                });
            }
            // If marking fails, the same health command can retry against
            // this committed GOOD generation without promoting twice.
            io::publish(update);
        }
        (_, Valid) => {}
    }
    let elapsed = io::health();
    // NVS diagnostics are best effort. Readers see this boot's own
    // measurement even if the partition is out of room for diagnostics.
    io::save_health(elapsed);
    io::locked(|s| {
        let diag = &mut s.slots.diagnostics;
        diag.main_health_us = elapsed;
        diag.present_mask |= 1 << 4;
    });
    if state == ImageState::Pending {
        io::operation(c"usb-poc-mark-running-valid", true);
        let confirmed = match Main::inspect() {
            Ok((_, ImageState::Valid)) => true,
            Ok((_, ImageState::Pending)) => io::mark_valid(),
            _ => false,
        };
        if !confirmed {
            return Err(c"cannot confirm healthy USB OTA POC image");
        }
    }
    Ok(())
}

// Mount and remount have the same ordering. Publish the entire authority
// and diagnostic snapshot together before the first workspace status read.
// An I/O error or corrupt authority must never select an older SD journal.
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(in crate::ota) fn mount(
    scratch: &mut crate::ota::update_adapter::slot::Scratch,
) -> super::worker::Result {
    use crate::ota::update_adapter::slot as io;
    let directory = io::directory();
    let record = scratch.clear();
    let mut diagnostics = UpdateDiagnostics::EMPTY;
    let lookup = super::nvs::load(record);
    super::nvs::diagnostics(&mut diagnostics);
    let source = io::locked(|s| {
        s.slots.load(lookup as i32, Some(record));
        s.slots.diagnostics = diagnostics;
        s.slots.state
    });
    match source {
        Lookup::Absent => scratch.journal().load(),
        Lookup::Present => {}
        _ => return Err(c"USB OTA POC record is corrupt or unavailable"),
    }
    if !directory {
        return Err(c"cannot create OTA transaction directory");
    }
    Ok(())
}
