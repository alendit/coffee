//! USB writes borrow one PSRAM block until the storage worker settles.
//! A sender that misses its deadline still consumes that receipt before it
//! can reuse the block. HTTP owns the network prefix for an entire batch.
#![forbid(unsafe_code)]
use super::{Authority, GOOD, Id, MAX_IMAGE, READY, Upload, valid_id};
use crate::ota::{
    update::{RECEIVE_ABORT, RECEIVE_BEGIN, RECEIVE_FINISH, RECEIVE_STREAM, RECEIVE_WRITE, Update},
    update_adapter::Buffer,
};
use crate::snapshots::{ReceiveStats, UpdateRequest as Request};

const BLOCK: u32 = 8192;

struct Transfer {
    block: Buffer,
    lease: u32,
    http: bool,
    upload: Option<Upload>,
    durable: u32,
    failed: bool,
}
struct Pending {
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
    pub(in crate::ota) fn http_id(&self, id: &Id, abort: bool) -> u32 {
        self.transfer
            .as_ref()
            .filter(|t| {
                t.http && (!t.failed || abort) && t.upload.as_ref().is_some_and(|u| &u.digest == id)
            })
            .map_or(0, |t| t.lease)
    }
    pub(in crate::ota) fn snapshot(
        &self,
        out: &mut Upload,
        durable: &mut u32,
        failed: &mut bool,
    ) -> bool {
        let Some(t) = self.transfer.as_ref().filter(|t| t.http) else {
            return false;
        };
        let Some(upload) = &t.upload else {
            return false;
        };
        *out = *upload;
        *durable = t.durable;
        *failed = t.failed;
        true
    }

    pub(in crate::ota) fn ready(&self, lease: u32) -> Option<&Upload> {
        let t = self.session(lease)?;
        let upload = t.upload.as_ref()?;
        (!t.failed
            && self.stats.bytes_received == upload.size
            && (!t.http || t.durable == upload.size))
            .then_some(upload)
    }

    fn claim(
        &mut self,
        req: &mut Request,
        block: Option<Buffer>,
        current: Option<&Authority>,
    ) -> bool {
        if req.job_id == 0 || self.job.is_some() {
            return false;
        }
        if req.kind == RECEIVE_BEGIN {
            let (Some(block), Some(record)) = (block, current) else {
                return false;
            };
            if self.pending()
                || self.storage
                || req.machine_off == 0
                || req.expected_generation != record.generation()
                || !matches!(record.state, GOOD | READY)
                || !(1..=MAX_IMAGE).contains(&req.size_bytes)
                || !valid_id(&req.sha256)
                || !valid_id(&req.release_id)
            {
                return false;
            }
            req.poc_lease = self.next;
            self.next = self.next.wrapping_add(1).max(1);
            self.transfer = Some(Transfer {
                block,
                lease: req.poc_lease,
                http: req.poc_http != 0,
                upload: None,
                durable: 0,
                failed: false,
            });
        } else {
            let Some(t) = self.session(req.poc_lease) else {
                return false;
            };
            let Some(up) = &t.upload else { return false };
            match req.kind {
                RECEIVE_WRITE
                    if !t.http
                        && !t.failed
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
            id: req.job_id,
            state: 0,
        });
        true
    }
    pub(in crate::ota) fn refused(&mut self, req: &Request) {
        if self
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
    pub(in crate::ota) fn complete(&mut self, id: u32, state: u8) {
        if let Some(job) = self.job.as_mut().filter(|j| j.id == id && j.state == 0) {
            job.state = state;
        }
    }
    pub(in crate::ota) fn poll(
        &mut self,
        req: &mut Request,
        wait: u64,
        out: Option<&mut ReceiveStats>,
    ) -> u8 {
        let Some(job) = self.job.as_ref().filter(|j| j.id == req.job_id) else {
            return 3;
        };
        if job.state == 0 {
            return 0;
        }
        let state = job.state;
        self.job = None;
        if state != 2 {
            return state;
        }
        match req.kind {
            RECEIVE_BEGIN => {
                let Some(up) = self.session(req.poc_lease).and_then(|t| t.upload.as_ref()) else {
                    return 3;
                };
                req.poc_target_slot = up.target;
            }
            RECEIVE_WRITE => {
                self.stats.storage_wait_us = self.stats.storage_wait_us.wrapping_add(wait);
                req.offset = self.stats.bytes_received;
            }
            RECEIVE_FINISH | RECEIVE_ABORT => {
                if self.transfer.is_some() {
                    return 3;
                }
                if let Some(out) = out {
                    *out = self.stats;
                }
            }
            _ => return 3,
        }
        2
    }
    pub(in crate::ota) fn opening(&self, req: &Request) -> bool {
        self.session(req.poc_lease)
            .is_some_and(|t| t.upload.is_none())
            && self
                .job
                .as_ref()
                .is_some_and(|j| j.id == req.job_id && j.state == 0)
    }
    pub(in crate::ota) fn opened(&mut self, req: &Request, upload: &Upload) -> bool {
        if !self.opening(req) {
            return false;
        }
        let Some(t) = &mut self.transfer else {
            return false;
        };
        t.upload = Some(*upload);
        self.stats = ReceiveStats {
            slot: upload.target,
            block_bytes: BLOCK,
            ..ReceiveStats::EMPTY
        };
        true
    }
    pub(in crate::ota) fn release(&mut self, lease: u32) -> Option<Buffer> {
        self.session(lease)?;
        self.transfer.take().map(|t| t.block)
    }
    pub(in crate::ota) fn block(&self, lease: u32, offset: u32, len: u32) -> Option<&Buffer> {
        let t = self.session(lease)?;
        let upload = t.upload.as_ref()?;
        (!t.failed
            && offset == self.stats.bytes_received
            && (1..=BLOCK).contains(&len)
            && len <= upload.size.saturating_sub(offset))
        .then_some(&t.block)
    }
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
            t.failed = true;
        } else {
            self.stats.bytes_received += len;
        }
    }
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
            && !t.failed
            && req.transaction_id == up.digest
            && req.offset == t.durable
            && req.offset == self.stats.bytes_received
            && req.valid_stream(up.size))
        .then_some(t)
    }
    pub(in crate::ota) fn stream_buffer(&self, req: &Request) -> Option<&Buffer> {
        self.http(req)
            .filter(|t| t.lease == req.poc_lease)
            .map(|t| &t.block)
    }
    pub(in crate::ota) fn unsynced(&self, lease: u32) -> bool {
        self.session(lease)
            .is_some_and(|t| t.http && !t.failed && self.stats.bytes_received > t.durable)
    }
}
impl Update {
    pub(in crate::ota) fn claim(
        &mut self,
        req: &mut Request,
        block: Option<Buffer>,
        current: Option<&Authority>,
    ) -> bool {
        !self.busy() && self.usb.claim(req, block, current)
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
    pub(in crate::ota) fn synced_usb(&mut self, lease: u32, failed: bool) {
        if self.usb.session(lease).is_none() || !self.usb_stream(false) {
            return;
        }
        let Some(t) = &mut self.usb.transfer else {
            return;
        };
        t.failed |= failed;
        if !t.failed {
            t.durable = self.usb.stats.bytes_received;
        }
    }
}
