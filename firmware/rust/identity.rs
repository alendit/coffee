//! One machine identity for recipe snapshots, recording, capture and wake.
//! Replacing the client revokes the outstanding wake and learned targets
//! before publishing any part of the replacement.
#![forbid(unsafe_code)]
use crate::{pump::state::Owner, snapshots::copy_text, storage::Corrections};

pub(crate) struct Identity {
    runtime: [u8; 65],
    profile: [u8; 65],
    firmware: [u8; 128],
    transport: [u8; 48],
    wake: Option<u64>,
}

impl Identity {
    pub(crate) const EMPTY: Self = Self {
        runtime: [0; 65],
        profile: [0; 65],
        firmware: [0; 128],
        transport: [0; 48],
        wake: None,
    };

    pub(crate) fn runtime(&self) -> &[u8; 65] {
        &self.runtime
    }

    fn equal(&self, value: &[u8]) -> bool {
        self.runtime.get(value.len()) == Some(&0) && self.runtime.starts_with(value)
    }

    pub(crate) fn matches(&self, value: &[u8]) -> bool {
        !value.is_empty() && self.equal(value)
    }

    pub(crate) fn bind(
        &mut self,
        pump: Option<&mut Owner>,
        learning: &mut Corrections,
        [runtime, profile, firmware, transport]: [&[u8]; 4],
    ) -> bool {
        let changed = !self.equal(runtime);
        let notify = if changed {
            self.wake = None;
            learning.invalidate();
            pump.is_some_and(Owner::detach)
        } else {
            false
        };
        copy_text(&mut self.runtime, runtime);
        copy_text(&mut self.profile, profile);
        copy_text(&mut self.firmware, firmware);
        copy_text(&mut self.transport, transport);
        notify
    }

    pub(crate) fn request(
        &mut self,
        expected: &[u8],
        seconds: u8,
        now: u64,
        started: bool,
        ready: bool,
    ) -> bool {
        if !started || !ready || !(1..=30).contains(&seconds) || !self.matches(expected) {
            return false;
        }
        let until = now.wrapping_add(u64::from(seconds) * 1_000_000);
        self.wake = Some(self.wake.unwrap_or(0).max(until));
        true
    }

    pub(crate) fn take(&mut self) -> Option<u64> {
        self.wake.take()
    }

    #[cfg(any(target_arch = "xtensa", feature = "record-host"))]
    #[inline(never)]
    pub(crate) fn record(&self, start: &mut crate::snapshots::Start) {
        start.runtime_id = self.runtime;
        start.profile_revision = self.profile;
        // The shot format reserves one more byte than machine metadata.
        copy_text(&mut start.firmware_revision, &self.firmware);
    }

    #[cfg(any(target_arch = "xtensa", feature = "logs-host"))]
    #[inline(never)]
    pub(crate) fn log(
        &self,
        runtime: &mut [u8; 65],
        profile: &mut [u8; 65],
        firmware: &mut [u8; 128],
        transport: &mut [u8; 48],
    ) {
        *runtime = self.runtime;
        *profile = self.profile;
        *firmware = self.firmware;
        *transport = self.transport;
    }
}
