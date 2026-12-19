//! The queue receives a detached command. Delivery may run the consumer
//! to completion before send returns, so reserve first and undo only a
//! rejected send. No lock spans a queue operation or a payload release.
#![forbid(unsafe_code)]
use super::{update::*, update_adapter::queue as io};
use crate::snapshots::UpdateRequest as Request;

pub(super) fn submit(req: &mut Request, prefix: &[u8]) -> u32 {
    if !io::available() {
        return 0;
    }
    let now = io::clock();
    if !io::with_activity(|owner, activity| owner.submit(req, now, activity, prefix)) {
        return req.job_id;
    }
    let sent = enqueue(req);
    io::locked(|owner| owner.delivered(req, sent));
    if sent { req.job_id } else { 0 }
}

pub(super) fn control(req: &mut Request) -> u32 {
    if !io::available() || !io::locked(|s| s.reserve_control(req)) {
        return 0;
    }
    if enqueue(req) {
        return req.job_id;
    }
    io::locked(|s| s.usb.refused(req));
    0
}

fn enqueue(req: &mut Request) -> bool {
    req.job_id = io::job(if req.kind == RESTORE { 3 } else { 4 });
    if req.job_id == 0 {
        return false;
    }
    if !io::send(req, 0) {
        io::publish_job(req.job_id, 3, Some(c"native OTA queue is full"));
        return false;
    }
    true
}
