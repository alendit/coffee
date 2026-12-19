//! The storage task owns the file, digest and PSRAM block from admission
//! until the last close. Only a durable GOOD record permits truncation.
//! A successful close, matching digest and durable READY precede success.
#![forbid(unsafe_code)]
use super::Upload;
use crate::ota::{
    staging::Stage,
    update,
    update::{RECEIVE_ABORT, RECEIVE_BEGIN, RECEIVE_FINISH, RECEIVE_STREAM, RECEIVE_WRITE},
    update_adapter::slot::{self as io, Block, File, Hash, Storage, clock, locked},
};
use crate::snapshots::UpdateRequest as Request;
use core::ffi::CStr;

pub(in crate::ota) type Result<T = ()> = core::result::Result<T, &'static CStr>;

pub(in crate::ota) struct Worker(Active);
// The two file formats share a single platform hash context. The worker
// cannot hold a writable SD file and a slot writer at the same time.
enum Active {
    Idle,
    Slot(Writer),
    Journal(Stage),
}
struct Writer {
    lease: u32,
    target: u8,
    file: File,
    hash: Hash,
    block: Block,
    _storage: Storage,
}

impl Worker {
    pub(in crate::ota) const EMPTY: Self = Self(Active::Idle);

    pub(in crate::ota) fn run(
        &mut self,
        req: &Request,
        mounted: bool,
        scratch: &mut io::Scratch,
        log: &mut io::Log,
    ) -> bool {
        let result = match req.kind {
            crate::ota::update::SLOT_PROVISION | crate::ota::update::SLOT_ACTIVATE => {
                super::install::run(req, mounted, scratch, matches!(self.0, Active::Journal(_)));
                return true;
            }
            RECEIVE_BEGIN => self.begin(req, mounted, scratch),
            RECEIVE_WRITE => self
                .writer(req)
                .and_then(|w| w.write(req.offset, req.length)),
            RECEIVE_STREAM => self.receive(req, mounted, scratch),
            RECEIVE_FINISH => self.finish(req, scratch),
            RECEIVE_ABORT => self.abort(req),
            update::BEGIN | update::STREAM | update::COMPLETE if io::absent() => {
                self.journal(req, mounted, scratch)
            }
            update::RESTORE => {
                if io::absent() && matches!(self.0, Active::Idle) {
                    crate::ota::readback::restore(req, mounted, scratch)
                } else {
                    locked(|s| s.restore(None));
                    Err(c"storage_unavailable")
                }
            }
            update::ACTIVATE if io::absent() && matches!(self.0, Active::Idle) => {
                crate::ota::activation::run(req, mounted, scratch, log);
                return true;
            }
            update::CONFIRM => {
                let confirmation = if io::absent() {
                    crate::ota::journal::healthy(req, scratch.journal())
                } else {
                    super::authority::health(req, scratch)
                };
                locked(|s| s.confirmed());
                confirmation
            }
            _ => {
                let error = c"legacy OTA is disabled by USB OTA POC authority";
                locked(|s| s.state(crate::ota::update::FAILED, error.to_bytes()));
                Err(error)
            }
        };
        let state = if result.is_ok() { 2 } else { 3 };
        io::publish_job(req.job_id, state, result.err());
        if matches!(
            req.kind,
            RECEIVE_BEGIN | RECEIVE_WRITE | RECEIVE_FINISH | RECEIVE_ABORT
        ) {
            locked(|s| s.usb.complete(req.job_id, state));
        }
        true
    }

    #[inline(never)]
    fn journal(&mut self, req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result {
        if req.kind == update::STREAM {
            io::operation(c"ota-stream", false);
            let result = match &mut self.0 {
                Active::Journal(stage) if mounted && locked(|s| s.current(req)) => {
                    stage.stream(req, scratch)
                }
                _ => Err(c"OTA stream is not receiving at the requested offset"),
            };
            if result.is_err() && matches!(self.0, Active::Journal(_)) {
                self.0 = Active::Idle;
            }
            locked(|s| s.synced(req, result.err().map_or(&[][..], CStr::to_bytes)));
            return result;
        }
        let result = if matches!(self.0, Active::Slot(_)) {
            Err(c"OTA storage is busy")
        } else if !mounted {
            self.0 = Active::Idle;
            io::operation(c"ota-sd-unavailable", false);
            Err(c"SD storage is unavailable")
        } else if req.kind == update::BEGIN {
            self.0 = Active::Idle;
            Stage::begin(req, scratch).map(|stage| {
                let existing = stage.is_none();
                if let Some(writer) = stage {
                    self.0 = Active::Journal(writer);
                }
                locked(|s| s.opened(existing));
            })
        } else {
            match core::mem::replace(&mut self.0, Active::Idle) {
                Active::Journal(stage) if locked(|s| s.current(req)) => stage
                    .complete(req, scratch)
                    .map(|()| locked(|s| s.state(update::STAGED, &[]))),
                _ => Err(c"OTA staging file is incomplete or not durable"),
            }
        };
        if let Err(message) = result {
            locked(|s| s.state(update::FAILED, message.to_bytes()));
        }
        result
    }

    fn writer(&mut self, req: &Request) -> Result<&mut Writer> {
        match &mut self.0 {
            Active::Slot(w) if w.lease == req.poc_lease => Ok(w),
            _ => Err(c"USB POC receive lease is stale"),
        }
    }

    #[inline(never)]
    fn begin(&mut self, req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result {
        let stale = c"USB POC receive admission changed";
        if !matches!(self.0, Active::Idle) {
            return Err(stale);
        }
        if !locked(|s| s.usb.opening(req)) {
            return Err(stale);
        }
        match Writer::open(req, mounted, scratch) {
            Ok(writer) => {
                self.0 = Active::Slot(writer);
                Ok(())
            }
            Err(error) => {
                locked(|s| s.usb.release(req.poc_lease));
                Err(error)
            }
        }
    }

    fn abort(&mut self, req: &Request) -> Result {
        let target = self.writer(req)?.target;
        self.0 = Active::Idle;
        io::remove(target);
        locked(|s| s.usb.release(req.poc_lease));
        Ok(())
    }

    #[inline(never)]
    fn finish(&mut self, req: &Request, scratch: &mut io::Scratch) -> Result {
        let incomplete = c"USB POC receive is incomplete";
        let upload = locked(|s| s.usb.ready(req.poc_lease).copied()).ok_or(incomplete)?;
        let slot = self.writer(req)?.target;
        let Active::Slot(writer) = core::mem::replace(&mut self.0, Active::Idle) else {
            return Err(incomplete);
        };
        let result = writer.commit(&upload, scratch);
        if result.is_err() {
            io::remove(slot);
        }
        locked(|s| s.usb.release(req.poc_lease));
        result
    }

    #[inline(never)]
    fn receive(&mut self, req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result {
        io::receiving();
        let lease = req.poc_lease;
        let mut result = if mounted && locked(|s| s.receiving(req)) {
            self.writer(req)
                .and_then(|writer| writer.body(req, scratch))
        } else {
            Err(c"dual-slot HTTP receive is not active at the requested offset")
        };
        // A broken socket may leave complete blocks. Only acknowledge
        // their exact prefix once it has reached persistent storage.
        let failed =
            locked(|s| s.usb.unsynced(lease)) && !self.writer(req).is_ok_and(|w| w.file.sync());
        if failed {
            result = Err(c"dual-slot HTTP batch sync failed");
        }
        locked(|s| s.synced_usb(lease, failed));
        result
    }
}

impl Writer {
    #[inline(never)]
    fn open(req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result<Self> {
        let stale = c"USB POC receive admission changed";
        if !mounted {
            return Err(stale);
        }
        let next = scratch.current().ok_or(stale)?;
        if req.expected_generation != next.generation() {
            return Err(stale);
        }
        // Confirm on the storage task after delivery. A stale release,
        // failed partition lookup or allocation cannot modify either slot.
        io::Main::confirmed(&next.slots[next.good_index()].release)
            .ok_or(c"USB POC running release is not confirmed")?;
        let block = Block::receive().ok_or(c"USB POC receive buffer unavailable")?;
        let storage = Storage::reserve().ok_or(c"SD writer or legacy OTA is active")?;
        let upload = next
            .begin(
                req.size_bytes,
                &req.sha256,
                &req.release_id,
                req.fail_candidate_boot != 0,
            )
            .ok_or(c"USB POC state cannot admit a fresh receive")?;
        if !io::persist(next) {
            return Err(c"cannot durably clear candidate before receive");
        }
        io::publish(next);
        let target = upload.target;
        let res = Self::create(block, storage, target, req.poc_lease);
        if res
            .as_ref()
            .is_ok_and(|w| !locked(|s| s.usb.opened(req, &upload, w.block.loan())))
        {
            drop(res);
            io::remove(target);
            return Err(stale);
        }
        if res.is_err() {
            io::remove(target);
        }
        res
    }
    fn create(block: Block, storage: Storage, target: u8, lease: u32) -> Result<Self> {
        let mut file = File::open(target).ok_or(c"cannot open alternate USB POC slot")?;
        if !file.unbuffered() {
            return Err(c"cannot configure USB POC slot writer");
        }
        let hash = Hash::begin().ok_or(c"cannot initialize USB POC streaming hash")?;
        Ok(Self {
            lease,
            target,
            block,
            file,
            hash,
            _storage: storage,
        })
    }

    #[inline(never)]
    fn write(&mut self, offset: u32, len: u32) -> Result {
        if !locked(|s| s.usb.permits(self.lease, offset, len)) {
            return Err(c"stale or out-of-order USB POC block");
        }
        let started = clock();
        let written = self.file.write(&self.block, len);
        let after_write = clock();
        let hashed = written && self.hash.update(&self.block, len);
        let end = clock();
        locked(|s| {
            s.usb.wrote(
                self.lease,
                if hashed { len } else { 0 },
                after_write.wrapping_sub(started),
                if written {
                    end.wrapping_sub(after_write)
                } else {
                    0
                },
                end.wrapping_sub(started),
            )
        });
        if hashed {
            Ok(())
        } else {
            Err(c"USB POC block write/hash failed")
        }
    }

    fn body(&mut self, req: &Request, scratch: &mut io::Scratch) -> Result {
        let mut stream =
            io::Body::start(req, scratch).ok_or(c"cannot start native dual-slot HTTP receiver")?;
        let mut written = 0u32;
        let mut result = Ok(());
        while let Some(bytes) = stream.next() {
            for part in bytes.chunks(super::receive::BLOCK as usize) {
                self.block.copy(part);
                result = self.write(req.offset + written, part.len() as u32);
                if result.is_err() {
                    break;
                }
                written += part.len() as u32;
            }
            stream.release();
            if result.is_err() {
                break;
            }
        }
        let net = stream.finish();
        result?;
        if let Some(error) = net {
            return Err(error);
        }
        if written != req.length {
            return Err(c"dual-slot HTTP body length mismatch");
        }
        Ok(())
    }

    #[inline(never)]
    fn commit(mut self, upload: &Upload, scratch: &mut io::Scratch) -> Result {
        let failure = c"USB POC final sync or close failed";
        let mismatch = c"USB POC SHA/manifest mismatch or READY commit failed";
        let started = clock();
        let synced = self.file.sync();
        let sync_us = clock().wrapping_sub(started);
        if !self.file.close() || !synced {
            return Err(failure);
        }
        let digest = self.hash.finish().ok_or(failure)?;
        let next = scratch.current().ok_or(mismatch)?;
        if !next.finish(upload, upload.size, &hex(&digest), &upload.release) || !io::persist(next) {
            return Err(mismatch);
        }
        let elapsed = clock().wrapping_sub(started);
        io::publish(next);
        locked(|s| s.usb.finished(next.generation(), elapsed, sync_us));
        Ok(())
    }
}

pub(in crate::ota) use super::hex;
