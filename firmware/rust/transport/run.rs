//! Only the supervisor can begin a new run. Stop and first fault
//! survive a late worker start and are cleared together on retry.
#![forbid(unsafe_code)]
use super::worker_adapter::{COMMITTED, FAULTED, STOPPING};
use crate::snapshots::UartTraffic;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Phase {
    Idle,
    Starting,
    Running,
    Stopping,
}

pub(crate) struct Run {
    generation: u32,
    phase: Phase,
    fault: u8,
}

impl Run {
    pub(super) const EMPTY: Self = Self {
        generation: 0,
        phase: Phase::Idle,
        fault: 0,
    };

    pub(super) fn reset(&mut self, traffic: &mut UartTraffic) -> u32 {
        self.generation = self.generation.wrapping_add(1).max(1);
        self.phase = Phase::Starting;
        self.fault = 0;
        traffic.reset();
        self.generation
    }

    pub(crate) fn commit(&mut self) -> u32 {
        if self.phase != Phase::Starting {
            return 0;
        }
        self.phase = Phase::Running;
        self.generation
    }

    pub(super) fn stop(&mut self, fault: u8, traffic: &mut UartTraffic) -> u32 {
        self.phase = Phase::Stopping;
        if fault != 0 && self.fault == 0 {
            self.fault = fault;
            traffic.first_fault();
        }
        self.generation
    }

    pub(super) fn flags(&self) -> u8 {
        match self.phase {
            Phase::Running => COMMITTED,
            Phase::Stopping if self.fault != 0 => STOPPING | FAULTED,
            Phase::Stopping => STOPPING,
            Phase::Idle | Phase::Starting => 0,
        }
    }

    pub(super) fn fault(&self) -> u8 {
        self.fault
    }
    pub(crate) fn generation(&self) -> u32 {
        self.generation
    }
    pub(crate) fn active(&self) -> u32 {
        if self.phase == Phase::Running {
            self.generation
        } else {
            0
        }
    }
}
