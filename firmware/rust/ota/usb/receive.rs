//! USB writes borrow one PSRAM block until the storage worker settles.
//! A sender that misses its deadline still consumes that receipt before it
//! can reuse the block. HTTP owns the network prefix for an entire batch.
#![forbid(unsafe_code)]
use super::{Authority, GOOD, Id, MAX_IMAGE, READY, Slot, Upload, valid_id};
use crate::ota::{
    update::{RECEIVE_ABORT, RECEIVE_BEGIN, RECEIVE_FINISH, RECEIVE_STREAM, RECEIVE_WRITE, Update},
    update_adapter::Loan,
};
use crate::snapshots::{ReceiveStats, UpdateRequest as Request};
use core::mem::MaybeUninit;

pub(in crate::ota) const BLOCK: u32 = 8192;
impl Authority {
    pub(super) fn begin(
        &mut self,
        size: u32,
        digest: &Id,
        release: &Id,
        fail: bool,
    ) -> Option<Upload> {
        if !self.valid()
            || self.generation() == u32::MAX
            || !matches!(self.state, GOOD | READY)
            || !(1..=MAX_IMAGE).contains(&size)
            || !valid_id(digest)
            || !valid_id(release)
        {
            return None;
        }
        let up = Upload {
            size,
            digest: *digest,
            release: *release,
            target: self.good ^ 1,
            fail_boot: fail.into(),
        };
        self.slots[self.alternate()] = Slot::EMPTY;
        self.advance(GOOD).then_some(up)
    }
    pub(super) fn finish(&mut self, up: &Upload, size: u32, digest: &Id, release: &Id) -> bool {
        if !self.valid()
            || self.generation() == u32::MAX
            || self.state != GOOD
            || up.target != self.good ^ 1
            || up.fail_boot > 1
            || size != up.size
            || !(1..=MAX_IMAGE).contains(&size)
            || !self.slots[self.alternate()].empty()
            || !valid_id(digest)
            || !valid_id(release)
            || digest != &up.digest
            || release != &up.release
        {
            return false;
        }
        self.slots[self.alternate()] = Slot {
            size: size.to_le_bytes(),
            digest: *digest,
            release: *release,
        };
        self.fail_boot = up.fail_boot;
        self.advance(READY)
    }
}

#[derive(PartialEq, Eq)]
enum State {
    Receiving,
    Failed,
    Cancelling,
}

struct Transfer {
    lease: u32,
    http: bool,
    upload: Option<Upload>,
    durable: u32,
    state: State,
}
// An address can travel only on the successful begin receipt. Its
// allocation stays with the storage worker for the entire transfer.
pub(in crate::ota) enum Receipt {
    Pending,
    Failed,
    Opened(Loan),
    Done,
}
struct Pending {
    loan: Option<Loan>,
    id: u32,
    state: u8,
}

pub(in crate::ota) struct Receiver {
    transfer: Option<Transfer>,
    next: u32,
    job: Option<Pending>,
    stats: ReceiveStats,
    control: bool,
    storage: bool,
}

impl Receiver {
    pub(in crate::ota) const EMPTY: Self = Self {
        transfer: None,
        next: 1,
        job: None,
        stats: ReceiveStats::EMPTY,
        control: false,
        storage: false,
    };

    pub(in crate::ota) fn pending(&self) -> bool {
        self.control || self.job.is_some() || self.transfer.is_some()
    }
    pub(in crate::ota) fn control(&mut self, claim: bool) -> bool {
        if claim && self.pending() {
            return false;
        }
        self.control = claim;
        true
    }
    pub(in crate::ota) fn storage(&self) -> bool {
        self.storage
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn reserve(&mut self, claim: bool) -> bool {
        if claim && self.storage {
            return false;
        }
        self.storage = claim;
        true
    }

    fn session(&self, lease: u32) -> Option<&Transfer> {
        self.transfer.as_ref().filter(|t| t.lease == lease)
    }
    // A caller that has given up its block can never write it again.
    // Preserve the lease until storage has actually released its writer.
    pub(super) fn abandon(&mut self, lease: u32) {
        if let Some(t) = self.transfer.as_mut().filter(|t| t.lease == lease) {
            t.state = State::Cancelling;
        }
    }

    pub(super) fn cancellation(&self) -> Option<u32> {
        self.transfer
            .as_ref()
            .filter(|t| t.state == State::Cancelling)
            .map(|t| t.lease)
    }

    pub(in crate::ota) fn http_id(&self, id: &Id, abort: bool) -> u32 {
        self.transfer
            .as_ref()
            .filter(|t| {
                t.http
                    && (t.state == State::Receiving || abort)
                    && t.upload.as_ref().is_some_and(|u| &u.digest == id)
            })
            .map_or(0, |t| t.lease)
    }
    pub(super) fn snapshot(&self) -> Option<(Upload, u32, bool)> {
        let t = self.transfer.as_ref().filter(|t| t.http)?;
        Some((t.upload?, t.durable, t.state != State::Receiving))
    }

    pub(in crate::ota) fn ready(&self, lease: u32) -> Option<&Upload> {
        let t = self.session(lease)?;
        let upload = t.upload.as_ref()?;
        (t.state == State::Receiving
            && self.stats.bytes_received == upload.size
            && (!t.http || t.durable == upload.size))
            .then_some(upload)
    }

    fn claim(&mut self, req: &mut Request, current: Option<&Authority>) -> bool {
        if req.job_id == 0 || self.job.is_some() {
            return false;
        }
        if req.kind == RECEIVE_BEGIN {
            let Some(record) = current else {
                return false;
            };
            if self.pending()
                || self.storage
                || req.machine_off == 0
                || !matches!(record.state, GOOD | READY)
                || !(1..=MAX_IMAGE).contains(&req.size_bytes)
                || !valid_id(&req.sha256)
                || !valid_id(&req.release_id)
            {
                return false;
            }
            req.expected_generation = record.generation();
            req.poc_lease = self.next;
            self.next = self.next.wrapping_add(1).max(1);
            self.transfer = Some(Transfer {
                lease: req.poc_lease,
                http: req.poc_http != 0,
                upload: None,
                durable: 0,
                state: State::Receiving,
            });
        } else {
            let Some(t) = self.session(req.poc_lease) else {
                return false;
            };
            let Some(up) = &t.upload else { return false };
            match req.kind {
                RECEIVE_WRITE
                    if !t.http
                        && t.state == State::Receiving
                        && (1..=BLOCK).contains(&req.length)
                        && req.length <= up.size.saturating_sub(self.stats.bytes_received) =>
                {
                    req.offset = self.stats.bytes_received
                }
                RECEIVE_ABORT => {}
                RECEIVE_FINISH if self.ready(t.lease).is_some() => {}
                _ => return false,
            }
        }
        self.job = Some(Pending {
            loan: None,
            id: req.job_id,
            state: 0,
        });
        true
    }
    pub(in crate::ota) fn refused(&mut self, req: &Request) {
        if matches!(
            req.kind,
            crate::ota::update::SLOT_PROVISION | crate::ota::update::SLOT_ACTIVATE
        ) {
            self.control = false;
        } else if self
            .job
            .as_ref()
            .is_some_and(|job| job.id == req.job_id && job.state == 0)
        {
            self.job = None;
            if req.kind == RECEIVE_BEGIN {
                self.transfer = None;
            }
        }
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn complete(&mut self, id: u32, state: u8) {
        if let Some(job) = self.job.as_mut().filter(|j| j.id == id && j.state == 0) {
            job.state = state;
        }
    }
    pub(in crate::ota) fn poll(
        &mut self,
        req: &mut Request,
        wait: u64,
        out: Option<&mut MaybeUninit<ReceiveStats>>,
    ) -> Receipt {
        let Some(job) = self.job.as_mut().filter(|j| j.id == req.job_id) else {
            return Receipt::Failed;
        };
        if job.state == 0 {
            return Receipt::Pending;
        }
        let state = job.state;
        let loan = job.loan.take();
        self.job = None;
        if state != 2 {
            return Receipt::Failed;
        }
        match req.kind {
            RECEIVE_BEGIN => {
                let Some(up) = self.session(req.poc_lease).and_then(|t| t.upload.as_ref()) else {
                    return Receipt::Failed;
                };
                req.poc_target_slot = up.target;
                return loan.map_or(Receipt::Failed, Receipt::Opened);
            }
            RECEIVE_WRITE => {
                self.stats.storage_wait_us = self.stats.storage_wait_us.wrapping_add(wait);
                req.offset = self.stats.bytes_received;
            }
            RECEIVE_FINISH | RECEIVE_ABORT => {
                if self.transfer.is_some() {
                    return Receipt::Failed;
                }
                if let Some(out) = out {
                    out.write(self.stats);
                }
            }
            _ => return Receipt::Failed,
        }
        Receipt::Done
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn opening(&self, req: &Request) -> bool {
        self.session(req.poc_lease)
            .is_some_and(|t| t.upload.is_none())
            && self
                .job
                .as_ref()
                .is_some_and(|j| j.id == req.job_id && j.state == 0)
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn opened(&mut self, req: &Request, upload: &Upload, loan: Loan) -> bool {
        if !self.opening(req) {
            return false;
        }
        let Some(t) = &mut self.transfer else {
            return false;
        };
        let Some(job) = self.job.as_mut() else {
            return false;
        };
        job.loan = Some(loan);
        t.upload = Some(*upload);
        self.stats = ReceiveStats {
            slot: upload.target,
            block_bytes: BLOCK,
            ..ReceiveStats::EMPTY
        };
        true
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn release(&mut self, lease: u32) {
        if self.session(lease).is_some() {
            self.transfer = None;
        }
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn permits(&self, lease: u32, offset: u32, len: u32) -> bool {
        self.session(lease).is_some_and(|t| {
            t.state == State::Receiving
                && offset == self.stats.bytes_received
                && (1..=BLOCK).contains(&len)
                && t.upload
                    .as_ref()
                    .is_some_and(|u| len <= u.size.saturating_sub(offset))
        })
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn wrote(
        &mut self,
        lease: u32,
        len: u32,
        written: u64,
        hashed: u64,
        total: u64,
    ) {
        if self.session(lease).is_none() {
            return;
        }
        let Some(t) = &mut self.transfer else { return };
        self.stats.fwrite_us = self.stats.fwrite_us.wrapping_add(written);
        self.stats.sha_update_us = self.stats.sha_update_us.wrapping_add(hashed);
        self.stats.write_total_us = self.stats.write_total_us.wrapping_add(total);
        if len == 0 {
            t.state = State::Failed;
        } else {
            self.stats.bytes_received += len;
        }
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn finished(&mut self, generation: u32, elapsed: u64, sync: u64) {
        self.stats.generation = generation;
        self.stats.finish_us = elapsed;
        self.stats.sync_us = sync;
    }
    fn http(&self, req: &Request) -> Option<&Transfer> {
        let t = self.transfer.as_ref()?;
        let up = t.upload.as_ref()?;
        (self.job.is_none()
            && t.http
            && t.state == State::Receiving
            && req.transaction_id == up.digest
            && req.offset == t.durable
            && req.offset == self.stats.bytes_received
            && req.valid_stream(up.size))
        .then_some(t)
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn unsynced(&self, lease: u32) -> bool {
        self.session(lease).is_some_and(|t| {
            t.http && t.state == State::Receiving && self.stats.bytes_received > t.durable
        })
    }
}
impl Update {
    pub(in crate::ota) fn claim(&mut self, req: &mut Request) -> bool {
        !self.busy() && self.usb.claim(req, self.slots.present())
    }
    pub(in crate::ota) fn stream(&mut self, req: &mut Request) -> bool {
        if req.kind != RECEIVE_STREAM {
            return false;
        }
        let Some(t) = self.usb.http(req) else {
            return false;
        };
        req.poc_lease = t.lease;
        self.usb_stream(true)
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn receiving(&self, req: &Request) -> bool {
        self.streaming() && self.usb.http(req).is_some_and(|t| t.lease == req.poc_lease)
    }
    pub(in crate::ota) fn synced_usb(&mut self, lease: u32, failed: bool) {
        if self.usb.session(lease).is_none() || !self.usb_stream(false) {
            return;
        }
        let Some(t) = &mut self.usb.transfer else {
            return;
        };
        if failed && t.state == State::Receiving {
            t.state = State::Failed;
        }
        if t.state == State::Receiving {
            t.durable = self.usb.stats.bytes_received;
        }
    }
}
