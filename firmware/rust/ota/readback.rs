//! Read a staged file through EOF once. The release scanner sees exactly
//! the bytes hashed, including a marker that straddles the buffer boundary.
#![forbid(unsafe_code)]
use super::{
    identity::Scanner,
    record::Id,
    staging::Path,
    update_adapter::slot::{self as io, Block, File, Hash, locked},
    usb::worker::{Result, hex},
};
use crate::snapshots::UpdateRequest as Request;

const INTERVAL: u32 = 64 * 1024;
pub(super) fn restore(req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result {
    io::operation(c"ota-candidate-restore", true);
    let result = inspect(req, mounted, scratch);
    // A failed probe belongs to this job. Preserve the journal projection.
    locked(|s| s.restore(result.is_ok().then_some(req)));
    result
}

#[inline(never)]
fn inspect(req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result {
    if !mounted {
        return Err(c"storage_unavailable");
    }
    let paths = scratch.paths(req)?;
    let path = &paths.candidate;
    match io::size(path) {
        Err(()) => return Err(c"candidate_inspect_failed"),
        Ok(None) => {
            return Err(match io::size(&paths.partial) {
                Ok(Some(_)) => c"partial_after_reset",
                Ok(None) => c"candidate_missing",
                Err(()) => c"partial_inspect_failed",
            });
        }
        Ok(Some(n)) if n != req.size_bytes => return Err(c"candidate_size_mismatch"),
        _ => {}
    }
    io::operation(c"ota-verify-candidate", true);
    let mut scan = Scanner::EMPTY;
    let matches = digest(path, req.size_bytes, &req.sha256, Some(&mut scan))
        .ok_or(c"candidate_hash_unavailable")?;
    if !matches {
        return Err(c"candidate_hash_mismatch");
    }
    if !scan.found() {
        return Err(c"candidate_release_unavailable");
    }
    if !scan.matches(&req.release_id) {
        return Err(c"candidate_release_mismatch");
    }
    Ok(())
}

#[inline(never)]
pub(super) fn digest(
    path: &Path,
    size: u32,
    expected: &Id,
    mut scan: Option<&mut Scanner>,
) -> Option<bool> {
    let mut file = File::reader(path)?;
    let mut block = Block::dma().or_else(|| Block::allocate(INTERVAL))?;
    let mut hash = Hash::begin()?;
    let mut total = 0;
    let mut next = INTERVAL;
    loop {
        let bytes = file.read(&mut block)?;
        let count = bytes.len() as u32;
        if count != 0 {
            if count > size - total || !hash.update_bytes(bytes) {
                return None;
            }
            if let Some(scanner) = scan.as_mut() {
                scanner.feed(bytes);
            }
            total += count;
            if total >= next {
                io::yield_storage();
                next = total + INTERVAL;
            }
        }
        if count < block.capacity() {
            break;
        }
    }
    if total != size {
        return None;
    }
    Some(&hex(&hash.finish()?) == expected)
}
