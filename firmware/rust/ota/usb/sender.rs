//! Synchronous USB transfers and HTTP control calls. The serial worker
//! can preempt queue delivery. Until a receipt exists even a timed-out
//! writer still owns its buffer, so expiry waits for that receipt.
#![forbid(unsafe_code)]
use super::{
    Authority,
    receive::{BLOCK, Receipt},
};
use crate::{
    ota::{
        record::Id,
        update::*,
        update_adapter::{Loan, queue as io},
    },
    snapshots::{ReceiveStats, UpdateRequest as Request},
};
use core::mem::MaybeUninit;

fn deliver(req: &mut Request) -> bool {
    if !io::available() {
        return false;
    }
    req.job_id = io::job(4);
    if req.job_id == 0 {
        return false;
    }
    if !io::locked(|s| s.claim(req)) {
        io::publish_job(
            req.job_id,
            3,
            Some(c"USB POC storage command is unavailable"),
        );
        return false;
    }
    if !io::send(req, 5000) {
        io::locked(|s| s.usb.refused(req));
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
) -> Receipt {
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
        match state {
            Receipt::Pending => (),
            Receipt::Opened(_) if expired => {
                // The worker succeeded after our deadline. Keep the
                // lease for cancellation, but never expose its address.
                return Receipt::Failed;
            }
            Receipt::Failed => {
                req.poc_lease = 0;
                return Receipt::Failed;
            }
            _ if expired => return Receipt::Failed,
            result => return result,
        }
        expired |= now.wrapping_sub(sent) >= timeout;
        io::pause();
    }
}

pub(in crate::ota) fn begin(req: &mut Request) -> Option<Loan> {
    if !deliver(req) {
        req.poc_lease = 0;
        return None;
    }
    match wait(req, 0, None, None) {
        Receipt::Opened(loan) => Some(loan),
        _ if req.poc_lease != 0 && req.poc_http != 0 => {
            // HTTP has no lease output. Close a successful late open
            // here. A refused cancellation remains addressable by ID.
            req.kind = RECEIVE_ABORT;
            if deliver(req) {
                wait(req, 0, None, None);
            }
            None
        }
        _ => None,
    }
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
    (deliver(&mut req) && matches!(wait(&mut req, started, None, None), Receipt::Done))
        .then_some(req.offset)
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
    deliver(&mut req) && matches!(wait(&mut req, 0, stats, out), Receipt::Done)
}

pub(in crate::ota) fn http(id: &Id, abort: bool) -> bool {
    let lease = io::locked(|s| s.usb.http_id(id, abort));
    close(lease, abort, None, None)
}
