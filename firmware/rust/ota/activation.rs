//! SD-journal activation runs on the storage task. Keep the candidate
//! and backup identities pinned through the last UART check. A retry can
//! reuse only a verified backup for the exact same transaction.
#![forbid(unsafe_code)]
use super::{
    BACKUP_VERIFIED,
    journal::Journal,
    readback::digest,
    record::{Id, MAX_IMAGE},
    update,
    update_adapter::slot::{self as io, Block, File, Hash, Main, clock, locked},
    usb::worker::{Result, hex},
};
use crate::snapshots::UpdateRequest as Request;

const INTERRUPTED: &core::ffi::CStr = c"UART activity canceled firmware activation";
const VERIFY: &core::ffi::CStr = c"backup verification or durable journal failed";

pub(super) fn run(req: &Request, mounted: bool, scratch: &mut io::Scratch, log: &mut io::Log) {
    let result = if mounted {
        io::panic_context(req);
        io::operation(c"ota-activate", false);
        activate(req, scratch.journal(), log)
    } else {
        io::operation(c"ota-sd-unavailable", false);
        Err(c"SD storage is unavailable")
    };
    if let Err(message) = result {
        let state = if mounted {
            update::STAGED
        } else {
            update::FAILED
        };
        locked(|s| s.state(state, message.to_bytes()));
        io::publish_job(req.job_id, 3, Some(message));
        return;
    }
    locked(|s| s.state(update::REBOOTING, &[]));
    io::publish_job(req.job_id, 2, None);
    io::wait_frame(&req.transaction_id);
    io::restart(100);
}

#[inline(never)]
fn activate(req: &Request, j: &mut Journal, log: &mut io::Log) -> Result {
    if !locked(|s| s.current(req)) {
        return Err(c"staged transaction identity changed");
    }
    let idle = io::activity();
    if req.machine_off == 0 || clock().saturating_sub(idle) < 30_000_000 {
        return Err(c"activation requires machine off and 30 s UART idle");
    }
    let main = Main::layout().ok_or(c"current app does not match OTA main slot")?;
    j.paths.fill(req)?;
    j.backup.backup(&req.transaction_id);
    io::operation(c"ota-verify-candidate", true);
    if digest(&j.paths.candidate, req.size_bytes, &req.sha256, None) != Some(true) {
        return Err(c"staged candidate failed identity verification");
    }
    let reuse = reusable(req, j);
    match main.state() {
        io::Boot::Error => return Err(c"cannot inspect current main image state"),
        io::Boot::Untracked => j.untracked()?,
        io::Boot::Pending => return Err(c"current main image is still pending verification"),
        _ => {}
    }
    locked(|s| s.activating(req));
    if !reuse {
        if !matches!(io::size(&j.backup), Ok(None)) {
            return Err(c"immutable backup path already exists");
        }
        let bytes = main
            .verify(&mut j.metadata)
            .filter(|n| (1..=MAX_IMAGE).contains(n))
            .ok_or(c"current main image failed verification")?;
        io::operation(c"ota-backup-copy", true);
        log.set(false);
        if let Err(error) = backup(req, j, &main, idle, bytes) {
            log.set(true);
            return Err(error);
        }
    }
    if io::activity() != idle {
        log.set(true);
        return Err(INTERRUPTED);
    }
    io::operation(c"ota-select-recovery", true);
    if !io::select_recovery() {
        log.set(true);
        return Err(c"recovery boot selection failed");
    }
    Ok(())
}

#[inline(never)]
fn reusable(req: &Request, j: &mut Journal) -> bool {
    j.load();
    let Some(record) = j.current() else {
        return false;
    };
    if record.transaction != req.transaction_id
        || record.phase != BACKUP_VERIFIED
        || record.candidate_bytes != req.size_bytes.to_le_bytes()
        || record.candidate_digest != req.sha256
        || record.candidate != req.release_id
    {
        return false;
    }
    io::operation(c"ota-verify-backup", true);
    digest(&j.backup, record.backup_size(), &record.backup_digest, None) == Some(true)
}

#[inline(never)]
fn backup(req: &Request, j: &mut Journal, main: &Main, idle: u64, bytes: u32) -> Result {
    j.paths.partial.temporary(&req.transaction_id);
    io::discard(&j.paths.partial);
    let mut file = File::create(&j.paths.partial).ok_or(c"cannot create durable SD backup")?;
    let copied = copy(main, &mut file, bytes, idle, &mut j.copy_digest);
    io::operation(c"ota-backup-sync", true);
    // Always close even when sync or a prior transfer failed. Preserve
    // the first failure and never rename a partial or unsynced backup.
    let synced = file.sync();
    let closed = file.close();
    match copied {
        Err(err) => Err(err),
        _ if !synced => Err(c"main-to-SD backup did not become durable"),
        _ if !closed => Err(c"main-to-SD backup close failed"),
        _ if io::activity() != idle => Err(INTERRUPTED),
        _ if !io::rename(&j.paths.partial, &j.backup) => {
            Err(c"verified backup could not be committed")
        }
        ok => ok,
    }
    .inspect_err(|_| io::discard(&j.paths.partial))?;
    io::operation(c"ota-journal-backup", true);
    j.prepare(req, bytes)?;
    io::operation(c"ota-verify-backup", true);
    if digest(&j.backup, bytes, &j.copy_digest, None) != Some(true) || !j.commit_backup() {
        return Err(VERIFY);
    }
    Ok(())
}

#[inline(never)]
fn copy(main: &Main, file: &mut File, bytes: u32, idle: u64, out: &mut Id) -> Result {
    const INTERVAL: u32 = 65536;
    let mut buffer = Block::dma()
        .or_else(|| Block::allocate(INTERVAL))
        .ok_or(c"cannot allocate SD backup copy buffer")?;
    let mut hash = Hash::begin().ok_or(c"cannot initialize main-to-SD backup hash")?;
    let mut offset = 0;
    let mut next = INTERVAL;
    while offset < bytes {
        if io::activity() != idle {
            return Err(INTERRUPTED);
        }
        let count = (bytes - offset).min(buffer.capacity());
        if !main.read(&mut buffer, offset, count)
            || !file.write(&buffer, count)
            || !hash.update(&buffer, count)
        {
            return Err(c"main-to-SD backup copy failed");
        }
        offset += count;
        if offset >= next {
            io::yield_storage();
            next = offset + INTERVAL;
        }
    }
    *out = hex(&hash.finish().ok_or(c"main-to-SD backup digest failed")?);
    Ok(())
}
