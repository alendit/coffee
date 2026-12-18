//! SD journal uploads are exclusive to the storage worker. A batch
//! acknowledges its offset only after the receiver has joined and the
//! file is durable. A candidate appears only after close and verification.
#![forbid(unsafe_code)]
use super::{
    identity::Scanner,
    record::{Id, valid_id},
    update_adapter::slot::{self as io, Block, File, Hash, clock, locked},
    usb::worker::{Result, hex},
};
use crate::snapshots::UpdateRequest as Request;

pub(super) struct Stage {
    file: File,
    hash: Hash,
    scanner: Scanner,
}

// The request carries the same validated, immutable transaction ID on
// every turn. No file path has to survive a failed or superseded upload.
#[derive(Clone, Copy)]
pub(super) struct Path([u8; 92]);
#[derive(Clone, Copy)]
pub(super) struct Paths {
    pub(super) candidate: Path,
    pub(super) partial: Path,
}
impl Paths {
    pub(super) const EMPTY: Self = Self {
        candidate: Path([0; 92]),
        partial: Path([0; 92]),
    };
    pub(super) fn fill(&mut self, req: &Request) -> Result<&Self> {
        if !valid_id(&req.transaction_id) {
            return Err(c"invalid OTA transaction");
        }
        self.candidate.set(&req.transaction_id, b".candidate");
        self.partial.set(&req.transaction_id, b".part");
        Ok(self)
    }
}
impl Path {
    pub(super) fn backup(&mut self, id: &Id) {
        self.set(id, b".backup");
    }
    pub(super) fn temporary(&mut self, id: &Id) {
        self.set(id, b".backup.tmp");
    }
    fn set(&mut self, id: &Id, suffix: &[u8]) {
        for (out, byte) in self
            .0
            .iter_mut()
            .take(91)
            .zip(b"/sd/coffee-ota/".iter().chain(&id[..64]).chain(suffix))
        {
            *out = *byte;
        }
    }
    pub(super) fn bytes(&self) -> &[u8; 92] {
        &self.0
    }
}

impl Stage {
    #[inline(never)]
    pub(super) fn begin(req: &Request, scratch: &mut io::Scratch) -> Result<Option<Self>> {
        io::operation(c"ota-begin", false);
        if !io::directory() {
            return Err(c"cannot create OTA staging directory");
        }
        let paths = scratch.paths(req)?;
        let candidate = &paths.candidate;
        if let Ok(Some(size)) = io::size(candidate) {
            io::operation(c"ota-verify-candidate", true);
            if size == req.size_bytes
                && super::readback::digest(candidate, size, &req.sha256, None) == Some(true)
            {
                return Ok(None);
            }
            return Err(c"transaction identity already has different staged bytes");
        }
        let path = &paths.partial;
        io::operation(c"ota-stage-open", true);
        let mut file = File::create(path).ok_or(c"cannot create OTA staging file")?;
        file.unbuffered();
        let Some(hash) = Hash::begin() else {
            drop(file);
            io::discard(path);
            return Err(c"cannot initialize OTA integrity verification");
        };
        Ok(Some(Self {
            file,
            hash,
            scanner: Scanner::EMPTY,
        }))
    }

    fn write(&mut self, data: &[u8], dma: Option<&mut Block>) -> Result {
        let start = clock();
        // One optional bounce buffer per batch. With no internal RAM
        // available, write the borrowed PSRAM block directly.
        let ok = if let Some(block) = dma {
            data.chunks(io::DMA as usize).all(|part| {
                block.copy(part);
                self.file.write(block, part.len() as u32)
            })
        } else {
            self.file.write_bytes(data)
        };
        if !ok {
            return Err(c"OTA stream SD write failed");
        }
        self.scanner.feed(data);
        if !self.hash.update_bytes(data) {
            return Err(c"OTA stream identity or SHA-256 update failed");
        }
        let elapsed = clock().wrapping_sub(start);
        locked(|s| s.wrote(elapsed));
        Ok(())
    }

    #[inline(never)]
    pub(super) fn stream(&mut self, req: &Request, scratch: &mut io::Scratch) -> Result {
        let mut body = io::Body::start(req, scratch).ok_or(c"cannot start native TCP receiver")?;
        let mut dma = Block::dma();
        let mut written = 0u32;
        let mut result = Ok(());
        while let Some(bytes) = body.next() {
            result = self.write(bytes, dma.as_mut());
            if result.is_err() {
                break;
            }
            written += bytes.len() as u32;
            body.release();
        }
        // Finish returns a held block even on a short write.
        let network = body.finish();
        result?;
        if let Some(error) = network {
            return Err(error);
        }
        if written != req.length {
            return Err(c"OTA stream length mismatch");
        }
        if !self.file.sync() {
            return Err(c"OTA stream sync failed");
        }
        Ok(())
    }

    #[inline(never)]
    pub(super) fn complete(self, req: &Request, scratch: &mut io::Scratch) -> Result {
        io::operation(c"ota-close-candidate", true);
        if !self.file.close() {
            return Err(c"OTA staging file close failed");
        }
        io::operation(c"ota-verify-stream", true);
        let digest = self
            .hash
            .finish()
            .ok_or(c"OTA stream integrity finalization failed")?;
        if hex(&digest) != req.sha256 {
            return Err(c"OTA image SHA-256 mismatch");
        }
        if !self.scanner.matches(&req.release_id) {
            return Err(c"OTA image release identity mismatch");
        }
        io::operation(c"ota-commit-candidate", true);
        let paths = scratch.paths(req)?;
        if !io::rename(&paths.partial, &paths.candidate) {
            return Err(c"cannot finalize durable OTA image");
        }
        Ok(())
    }
}
