//! Admit one detached command. Only its reservation spans the queue
//! operation. The consumer may already have completed it on return.
#![forbid(unsafe_code)]
use super::{
    command::*,
    receipts::{Dispatch, Request},
    submit_adapter::Producer,
};
use crate::{
    control,
    snapshots::{CommandReceipt, UartTransfer},
};

impl Producer {
    pub(super) fn submit(
        &mut self,
        port: u8,
        payload: &[u8],
        receipt: &mut core::mem::MaybeUninit<CommandReceipt>,
    ) -> u8 {
        if port >= 2 || payload.is_empty() {
            return INVALID;
        }
        let mut item = UartTransfer::EMPTY;
        let Some(dest) = item.bytes.get_mut(..payload.len()) else {
            return INVALID;
        };
        for (byte, &source) in dest.iter_mut().zip(payload) {
            *byte = source;
        }
        item.direction = port;
        item.length = payload.len() as u32;
        if !self.running() {
            return OFFLINE;
        }
        // Preempt only the active startup program. A pending safe-off
        // belongs to its worker even after power has been withdrawn.
        let mut cleanup = false;
        if port == 0
            && let Some(wake) = self.control(|core, now| {
                let active = core.startup_prime.active;
                if active {
                    control::preempt(Some(core));
                }
                cleanup = control::cleanup_allowed(Some(core), 0, now);
                active
            })
            && wake
        {
            self.notify();
        }
        let now = self.now();
        let decision = self.reserve(&mut item, |state, flags| {
            let worker =
                flags & (LIVE | WORKER | MEMBER | QUEUE) == (LIVE | WORKER | MEMBER | QUEUE);
            state.begin(Request {
                port,
                length: payload.len() as u8,
                now,
                worker,
                cleanup,
            })
        });
        match decision {
            Dispatch::Unavailable => return NO_WORKER,
            Dispatch::Owned => return OWNED,
            Dispatch::Full => return NO_RECEIPT,
            Dispatch::Busy(snapshot) => {
                receipt.write(snapshot);
            }
            Dispatch::Send(id) => {
                item.id = id;
                let sent = self.send(&mut item);
                let out = receipt.write(CommandReceipt::EMPTY);
                self.finish(|state| state.submitted(id, sent, out));
            }
        }
        ACCEPTED
    }
}
