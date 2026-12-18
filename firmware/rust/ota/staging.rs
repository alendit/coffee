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
pub(super) struct Path([u8; 90]);
impl Path {
    fn new(id: &Id, suffix: &[u8]) -> Result<Self> {
        if !valid_id(id) {
            return Err(c"invalid OTA transaction");
        }
        let mut path = Self([0; 90]);
        for (out, byte) in path
            .0
            .iter_mut()
            .zip(b"/sd/coffee-ota/".iter().chain(&id[..64]).chain(suffix))
        {
            *out = *byte;
        }
        Ok(path)
    }
    fn candidate(req: &Request) -> Result<Self> {
        Self::new(&req.transaction_id, b".candidate")
    }
    fn partial(req: &Request) -> Result<Self> {
        Self::new(&req.transaction_id, b".part")
    }
    pub(super) fn bytes(&self) -> &[u8; 90] {
        &self.0
    }
}

impl Stage {
    #[inline(never)]
    pub(super) fn begin(req: &Request) -> Result<Option<Self>> {
        io::operation(c"ota-begin", false);
        if !io::directory() {
            return Err(c"cannot create OTA staging directory");
        }
        let candidate = Path::candidate(req)?;
        if let Some(size) = io::size(&candidate) {
            io::operation(c"ota-verify-candidate", true);
            if size == req.size_bytes && io::digest(&candidate, size) == Some(req.sha256) {
                return Ok(None);
            }
            return Err(c"transaction identity already has different staged bytes");
        }
        let path = Path::partial(req)?;
        io::operation(c"ota-stage-open", true);
        let mut file = File::create(&path).ok_or(c"cannot create OTA staging file")?;
        file.unbuffered();
        let Some(hash) = Hash::begin() else {
            drop(file);
            io::discard(&path);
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
    pub(super) fn stream(&mut self, req: &Request) -> Result {
        let mut body = io::Body::start(req).ok_or(c"cannot start native TCP receiver")?;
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
    pub(super) fn complete(self, req: &Request) -> Result {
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
        if !io::rename(&Path::partial(req)?, &Path::candidate(req)?) {
            return Err(c"cannot finalize durable OTA image");
        }
        Ok(())
    }
}
