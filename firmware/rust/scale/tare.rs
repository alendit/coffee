//! A tare is verified only after a newer zero-weight sample from the
//! connection that completed the write. The manager and UI serialize queue
//! admission with the same short lock that protects the other radio commands.
use crate::snapshots::{TareInput as Input, TareView as View};
use core::mem::MaybeUninit;

pub(super) mod adapter;

include!(concat!(env!("OUT_DIR"), "/tare_commands.rs"));
const VERIFY_US: u64 = 2_500_000;

#[derive(Clone, Copy, PartialEq)]
#[repr(u8)]
enum Phase {
    Idle,
    Queued,
    Submitted,
    Delivered,
    Verified,
    Unknown,
}

// Shared by admission, GATT receipts and sample publication under owner_mux.
pub(super) struct Tare {
    started: u64,
    completed: u64,
    id: u32,
    acknowledged: u32,
    result: i32,
    generation: u32,
    sequence: u32,
    address: [u8; 6],
    address_type: u8,
    phase: Phase,
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
#[repr(u8)]
pub(super) enum Admission {
    Refused,
    Full,
    Accepted,
    Offline,
    Probing,
}

impl Tare {
    const IDLE: Self = Self {
        started: 0,
        completed: 0,
        id: 0,
        acknowledged: 0,
        result: 0,
        generation: 0,
        sequence: 0,
        address: [0; 6],
        address_type: 0,
        phase: Phase::Idle,
    };

    pub(super) fn busy(&self) -> bool {
        matches!(self.phase, Phase::Queued | Phase::Submitted)
    }

    fn pending(&self) -> bool {
        self.busy() || self.phase == Phase::Delivered
    }

    pub(super) fn deadline(&self) -> u64 {
        if self.phase == Phase::Delivered && self.completed != 0 {
            self.completed.saturating_add(VERIFY_US)
        } else {
            u64::MAX
        }
    }

    fn view(&self) -> View {
        View {
            started_us: self.started,
            completed_us: self.completed,
            deadline_us: self.deadline(),
            id: self.id,
            acknowledged: self.acknowledged,
            generation: self.generation,
            sequence: self.sequence,
            result: self.result,
            state: self.phase as u8,
            payload: [0x03, 0x0a, 0x01, 0x00, 0x00, 0x08],
            pending: self.pending() as u8,
            address_type: self.address_type,
            address: self.address,
        }
    }

    fn plan(&self, input: &Input) -> Option<Self> {
        if self.pending() || (input.automatic == 0 && input.ticket != self.id) {
            return None;
        }
        Some(Self {
            id: self.id.wrapping_add(1).max(1),
            acknowledged: self.id,
            phase: Phase::Queued,
            started: input.now_us,
            completed: 0,
            result: 0,
            generation: input.generation,
            sequence: input.sequence,
            address_type: input.address_type,
            address: input.address,
        })
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub(super) fn receipt(&mut self, input: &Input) -> Option<(View, bool)> {
        self.advance(RECEIPT, input)
            .then(|| (self.view(), self.phase == Phase::Delivered))
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub(super) fn enqueue(
        &mut self,
        input: &Input,
        send: impl FnOnce(u32, u32) -> bool,
    ) -> Admission {
        let Some(candidate) = self.plan(input) else {
            return Admission::Refused;
        };
        if !send(candidate.id, candidate.acknowledged) {
            return Admission::Full;
        }
        *self = candidate;
        Admission::Accepted
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub(super) fn admit(
        &mut self,
        owner: &super::lifecycle::Owner,
        ticket: u32,
        now_us: u64,
        automatic: bool,
        send: impl FnOnce(u32, u32) -> bool,
    ) -> (Admission, View) {
        let radio = owner.link_view();
        let result = if !radio.ready || !radio.connected || radio.command == 0 {
            Admission::Offline
        } else if owner.probe.busy() || owner.readback.pending() {
            Admission::Probing
        } else {
            let mut input = Input {
                generation: radio.generation,
                sequence: radio.sequence,
                ticket,
                now_us,
                automatic: automatic.into(),
                ..Input::EMPTY
            };
            if !owner.peer(&mut input.address_type, &mut input.address)
                && let Some(peer) = owner.search.selected()
            {
                input.address_type = peer.kind;
                input.address = peer.bytes;
            }
            self.enqueue(&input, send)
        };
        (result, self.view())
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub(super) fn submit(&mut self, ticket: u32, now_us: u64) -> Option<View> {
        self.advance(
            SUBMIT,
            &Input {
                ticket,
                now_us,
                ..Input::EMPTY
            },
        )
        .then(|| self.view())
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub(super) fn lost(&mut self, result: i32) -> Option<View> {
        self.advance(
            LOST,
            &Input {
                result,
                ..Input::EMPTY
            },
        )
        .then(|| self.view())
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub(super) fn observe(&mut self, input: &Input) -> Option<(View, bool)> {
        self.advance(OBSERVE, input)
            .then(|| (self.view(), self.phase == Phase::Verified))
    }

    fn advance(&mut self, op: u8, input: &Input) -> bool {
        match op {
            SUBMIT if self.phase == Phase::Queued && input.ticket == self.id => {
                self.phase = Phase::Submitted;
                self.started = input.now_us;
            }
            RECEIPT if self.phase == Phase::Submitted => {
                self.result = input.result;
                if input.result == 0 {
                    self.phase = Phase::Delivered;
                    self.completed = input.received_us;
                    self.generation = input.generation;
                    self.sequence = input.sequence;
                } else {
                    self.phase = Phase::Unknown;
                }
            }
            OBSERVE if self.phase == Phase::Delivered => {
                if input.valid != 0
                    && input.generation == self.generation
                    && input.sequence > self.sequence
                    && input.received_us > self.completed
                    && input.weight == 0
                {
                    self.phase = Phase::Verified;
                } else if self.completed != 0 && input.now_us >= self.deadline() {
                    self.phase = Phase::Unknown;
                    self.result = input.result;
                } else {
                    return false;
                }
            }
            LOST if self.pending() => {
                self.phase = Phase::Unknown;
                self.result = input.result;
            }
            _ => return false,
        }
        true
    }
}

fn step(
    state: &mut Tare,
    op: u8,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<View>>,
) -> bool {
    if op == BUSY {
        return state.busy();
    }
    let accepted = match (op, input) {
        (READ, _) => true,
        (PLAN | ENQUEUED, Some(input)) => {
            if let Some(candidate) = state.plan(input) {
                if op == PLAN {
                    if let Some(out) = out {
                        out.write(candidate.view());
                    }
                    return true;
                }
                *state = candidate;
                true
            } else {
                false
            }
        }
        (_, Some(input)) => state.advance(op, input),
        _ => false,
    };
    if let Some(out) = out {
        out.write(state.view());
    }
    accepted
}
