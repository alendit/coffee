//! Synchronous USB transfers and HTTP control calls. The serial worker
//! can preempt queue delivery. Until a receipt exists even a timed-out
//! writer still owns its buffer, so expiry waits for that receipt.
#![forbid(unsafe_code)]
use super::{Authority, MAX_IMAGE, receive::BLOCK};
use crate::{
    ota::{
        record::Id,
        update::*,
        update_adapter::{
            Buffer, queue as io,
            slot::{Block, Loan, Main},
        },
    },
    snapshots::{ReceiveStats, UpdateRequest as Request},
};
use core::mem::MaybeUninit;

fn deliver(req: &mut Request, block: &mut Option<Buffer>) -> bool {
    if !io::available() {
        return false;
    }
    req.job_id = io::job(4);
    if req.job_id == 0 {
        return false;
    }
    if !io::locked(|s| s.claim(req, block)) {
        io::publish_job(
            req.job_id,
            3,
            Some(c"USB POC storage command is unavailable"),
        );
        return false;
    }
    if !io::send(req, 5000) {
        *block = io::locked(|s| s.usb.refused(req));
        io::publish_job(req.job_id, 3, Some(c"USB POC storage queue timed out"));
        return false;
    }
    true
}

fn wait(
    req: &mut Request,
    started: u64,
    mut stats: Option<&mut MaybeUninit<ReceiveStats>>,
    mut out: Option<&mut MaybeUninit<Authority>>,
) -> bool {
    let timeout = if req.kind == RECEIVE_FINISH {
        60_000_000
    } else {
        30_000_000
    };
    let sent = io::clock();
    let mut expired = false;
    loop {
        let now = io::clock();
        let state = io::locked(|s| {
            s.poll(
                req,
                now.wrapping_sub(started),
                stats.as_deref_mut(),
                out.as_deref_mut(),
            )
        });
        if state != 0 {
            return state == 2 && !expired;
        }
        expired |= now.wrapping_sub(sent) >= timeout;
        io::pause();
    }
}

pub(in crate::ota) fn begin(req: &mut Request) -> Option<Loan> {
    if req.machine_off == 0 || !(1..=MAX_IMAGE).contains(&req.size_bytes) || !io::available() {
        return None;
    }
    // Published records have already passed wire validation. Copy only
    // this release and generation. Claim rechecks the generation after I/O.
    let release = io::locked(|s| {
        let record = s.slots.present()?;
        req.expected_generation = record.generation();
        matches!(record.state, super::GOOD | super::READY)
            .then_some(record.slots[record.good_index()].release)
    })?;
    Main::confirmed(&release)?;
    let allocation = Block::receive()?;
    let loan = Loan::from_block(&allocation);
    let mut block = Some(allocation);
    if !deliver(req, &mut block) {
        req.poc_lease = 0;
        if let Some(rejected) = block {
            drop(Block::own(rejected))
        }
        return None;
    }
    wait(req, 0, None, None).then_some(loan)
}

pub(in crate::ota) fn write(lease: u32, length: u32) -> Option<u32> {
    if lease == 0 || !(1..=BLOCK).contains(&length) {
        return None;
    }
    let mut req = Request::EMPTY;
    req.kind = RECEIVE_WRITE;
    req.length = length;
    req.poc_lease = lease;
    let started = io::clock();
    (deliver(&mut req, &mut None) && wait(&mut req, started, None, None)).then_some(req.offset)
}

pub(in crate::ota) fn close(
    lease: u32,
    abort: bool,
    stats: Option<&mut MaybeUninit<ReceiveStats>>,
    out: Option<&mut MaybeUninit<Authority>>,
) -> bool {
    if lease == 0 {
        return false;
    }
    let mut req = Request::EMPTY;
    req.kind = if abort { RECEIVE_ABORT } else { RECEIVE_FINISH };
    req.poc_lease = lease;
    deliver(&mut req, &mut None) && wait(&mut req, 0, stats, out)
}

pub(in crate::ota) fn http(id: &Id, abort: bool) -> bool {
    let lease = io::locked(|s| s.usb.http_id(id, abort));
    close(lease, abort, None, None)
}
