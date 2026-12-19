//! A control session and its request ledger are published together under
//! the transport lock. Validate the entire input before retiring any receipt.
#![forbid(unsafe_code)]
use super::*;
use crate::client::{Id, Session as SessionId, session_id};

pub(super) struct Request<'a> {
    pub session: &'a SessionId,
    pub runtime: &'a Id,
    pub profile: &'a Id,
    pub generation: u32,
    pub lease_ms: u32,
    pub service: bool,
}

fn text(field: &Id) -> Option<&[u8]> {
    let n = field.iter().position(|&b| b == 0)?;
    field.get(..n).filter(|s| !s.is_empty())
}

impl Core {
    pub(super) fn admit(
        &mut self,
        ledger: &mut RequestLedger,
        request: Request<'_>,
        now: u64,
    ) -> Option<bool> {
        let session = session_id(request.session)?;
        let runtime = text(request.runtime)?;
        let profile = text(request.profile)?;
        if request.generation == 0 || !lease(request.lease_ms) {
            return None;
        }
        let wake = self.startup_prime.held();
        if self.open(
            session,
            runtime,
            profile,
            request.generation,
            deadline(now, request.lease_ms),
            request.service,
        ) != OK
        {
            return None;
        }
        // Both destinations have exactly the validated session capacity.
        // No allocation or second admission can fail after opening.
        ledger.clear();
        ledger.session_id = self.session.session_id;
        Some(wake)
    }

    pub(super) fn open(
        &mut self,
        id: &[u8],
        runtime: &[u8],
        profile: &[u8],
        generation: u32,
        expires: u64,
        service: bool,
    ) -> u32 {
        if self.session.active {
            return BUSY;
        }
        if matches_id(&self.session.session_id, id) {
            return SESSION;
        }
        for d in 0..2 {
            let f = &self.framers[d];
            if (f.candidate.pinned && f.candidate.uses_plan)
                || (f.rescan.count != 0 && f.rescan.uses_plan)
                || self.injections[d].state == 2
            {
                return BUSY;
            }
        }
        if !service {
            self.preempt();
        }
        self.banks.clear();
        self.active_bank = 0;
        self.clear_owners();
        self.validated_frames = [0; 2];
        self.service_generation = 0;
        self.consumed_ids.clear();
        self.consumed_id_count = 0;
        self.injections.clear();
        self.adopted_generation = [0; 2];
        self.expiry_service_delay_us = [0; 2];
        self.session_descriptors.clear();
        self.session_descriptor_set = [false; 2];
        self.observations.clear();
        self.observation_head = 0;
        self.observation_count = 0;
        self.observation_sequence = 0;
        self.observation_lost = 0;
        self.frame_sequence = 0;
        self.executor_faults = 0;
        let s = &mut self.session;
        s.clear();
        s.active = true;
        s.service_session = service;
        s.run_generation = generation;
        s.lease_expires_us = expires;
        copy_id(&mut s.session_id, id);
        copy_id(&mut s.runtime_id, runtime);
        copy_id(&mut s.profile_revision, profile);
        OK
    }
}
