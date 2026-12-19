//! Discovery, candidate selection and handoff across link termination.
//! Only the manager starts scanning or consumes a queued request. A
//! disconnect may run first; it must not consume work still in the queue.
use super::{
    CONNECT_STAGE, CONNECTING, DISABLED, Owner, READY, RECONNECTING, SCAN_STAGE, SCANNING,
    SELECTABLE,
};

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq, Default)]
pub(crate) struct Peer {
    pub(in crate::scale) kind: u8,
    pub(in crate::scale) bytes: [u8; 6],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Candidate {
    pub(crate) peer: Peer,
    rssi: i8,
    service: bool,
    name: [u8; 24],
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
impl Candidate {
    pub(in crate::scale) fn from_report(turn: &crate::snapshots::RadioTurn) -> Option<Self> {
        let data = turn.advertisement.get(..usize::from(turn.length))?;
        let (true, service, bytes) = super::super::advertisement(data) else {
            return None;
        };
        let mut row = Self {
            peer: Peer {
                kind: turn.address_type,
                bytes: turn.address,
            },
            rssi: turn.rssi,
            service,
            ..EMPTY
        };
        let name = super::super::advertised_name(bytes, row.name.len());
        for (out, byte) in row.name.iter_mut().zip(name) {
            *out = byte;
        }
        Some(row)
    }
}

const EMPTY: Candidate = Candidate {
    peer: Peer {
        kind: 0,
        bytes: [0; 6],
    },
    rssi: 0,
    service: false,
    name: [0; 24],
};
const _: () = assert!(size_of::<Peer>() == 7 && size_of::<Candidate>() == 33);

#[derive(Clone, Copy)]
enum Intent {
    Scan,
    Select(Peer),
}
#[derive(Clone, Copy)]
enum Pending {
    Idle,
    Queued(Intent),
    Disconnecting(Intent),
}
#[derive(Clone, Copy)]
enum Scan {
    Manual,
    Automatic,
}

#[repr(u8)]
pub(crate) enum Action {
    Idle,
    Scan,
    Connect,
    StopForScan,
    StopForSelection,
}

pub(crate) struct Discovery {
    remembered: Option<Peer>,
    generation: u32,
    active: Option<Scan>,
    pending: Pending,
    rows: [Candidate; 8],
    count: u8,
}

impl Discovery {
    pub(super) const NEW: Self = Self {
        remembered: None,
        generation: 0,
        active: None,
        pending: Pending::Idle,
        rows: [EMPTY; 8],
        count: 0,
    };
    pub(super) fn stop(&mut self) {
        self.active = None;
        self.pending = Pending::Idle;
    }
    pub(crate) fn selected(&self) -> Option<Peer> {
        self.remembered
    }
    pub(crate) fn queued(&self) -> bool {
        matches!(self.pending, Pending::Queued(_))
    }
    pub(crate) fn generation(&self) -> u32 {
        self.generation
    }
    pub(crate) fn rows(&self) -> &[Candidate] {
        self.rows.get(..self.count as usize).unwrap_or_default()
    }
    fn begin(&mut self, manual: bool) -> u32 {
        self.generation = self.generation.wrapping_add(1).max(1);
        self.count = 0;
        self.active = Some(if manual {
            Scan::Manual
        } else {
            Scan::Automatic
        });
        self.generation
    }
    // Return false only on capacity loss. A stale report and a device
    // without the service are intentionally filtered, not dropped.
    pub(crate) fn observe(&mut self, generation: u32, c: &Candidate) -> bool {
        if self.active.is_none()
            || self.generation != generation
            || !(c.service || self.remembered == Some(c.peer))
        {
            return true;
        }
        let index = match self.rows().iter().position(|row| row.peer == c.peer) {
            Some(index) => index,
            None => {
                let index = self.count as usize;
                let Some(slot) = self.rows.get_mut(index) else {
                    return false;
                };
                *slot = EMPTY;
                slot.peer = c.peer;
                self.count += 1;
                index
            }
        };
        let Some(row) = self.rows.get_mut(index) else {
            return false;
        };
        row.service |= c.service;
        if c.rssi != 127 {
            row.rssi = c.rssi;
        }
        if c.name[0] != 0 {
            row.name = c.name;
            row.name[23] = 0;
        }
        true
    }
}

impl Owner {
    pub(crate) fn start_scan(&mut self) -> Option<(u32, i32)> {
        let manual = match self.view.status.state {
            SCANNING => true,
            RECONNECTING => false,
            _ => return None,
        };
        if self.search.active.is_some() {
            return None;
        }
        Some((self.search.begin(manual), if manual { 8000 } else { 2000 }))
    }

    pub(crate) fn configure(&mut self, device: Peer) -> bool {
        if self.view.status.state != DISABLED && self.search.remembered != Some(device) {
            return false;
        }
        self.search.remembered = Some(device);
        true
    }
    pub(crate) fn dial_started(&mut self, generation: u32, peer: Peer) {
        if self.current(generation) {
            self.dialing = Some(peer);
            self.search.remembered = Some(peer);
            self.cancel();
        }
    }

    pub(crate) fn peer(&self, kind: &mut u8, address: &mut [u8; 6]) -> bool {
        let peer = self.connected.unwrap_or(EMPTY.peer);
        *kind = peer.kind;
        *address = peer.bytes;
        self.connected.is_some()
    }

    fn accepts_request(&self) -> bool {
        matches!(self.view.status.state, SELECTABLE | READY | RECONNECTING)
            && matches!(self.search.pending, Pending::Idle)
            && self.search.active.is_none()
    }
    pub(crate) fn reserve_scan(&mut self) -> bool {
        if !self.accepts_request() {
            return false;
        }
        self.search.pending = Pending::Queued(Intent::Scan);
        true
    }
    pub(crate) fn reserve_selection(&mut self, id: u8, generation: u32) -> Option<Candidate> {
        if !self.accepts_request() || generation != self.search.generation {
            return None;
        }
        let candidate = *self.search.rows().get(id as usize)?;
        self.search.pending = Pending::Queued(Intent::Select(candidate.peer));
        Some(candidate)
    }

    // The lock spans reservation, zero-wait send and this result.
    // A full queue must not overwrite the saved device.
    pub(crate) fn submitted(&mut self, accepted: bool) {
        let Pending::Queued(intent) = self.search.pending else {
            return;
        };
        if !accepted {
            self.search.pending = Pending::Idle;
        } else if let Intent::Select(peer) = intent {
            self.search.remembered = Some(peer);
        }
    }

    fn drive(&mut self, intent: Intent, now: u64, peer: &mut Peer) -> Action {
        self.cancel();
        match intent {
            Intent::Scan if self.transition(SCANNING, SCAN_STAGE, now) => Action::Scan,
            Intent::Select(device) if self.transition(CONNECTING, CONNECT_STAGE, now) => {
                *peer = device;
                Action::Connect
            }
            _ => Action::Idle,
        }
    }

    pub(crate) fn dequeue(
        &mut self,
        now: u64,
        connected: bool,
        disconnecting: bool,
        peer: &mut Peer,
    ) -> Action {
        let Pending::Queued(intent) = self.search.pending else {
            return Action::Idle;
        };
        self.search.pending = Pending::Idle;
        let state = self.view.status.state;
        if matches!(state, READY | RECONNECTING) && (connected || disconnecting) {
            let (stage, stop) = match intent {
                Intent::Scan => (SCAN_STAGE, Action::StopForScan),
                Intent::Select(_) => (CONNECT_STAGE, Action::StopForSelection),
            };
            if state == READY && !self.transition(RECONNECTING, stage, now) {
                return Action::Idle;
            }
            self.search.pending = Pending::Disconnecting(intent);
            self.cancel();
            return if disconnecting { Action::Idle } else { stop };
        }
        if matches!(state, SELECTABLE | RECONNECTING) {
            self.drive(intent, now, peer)
        } else {
            Action::Idle
        }
    }

    pub(crate) fn waiting(&self) -> bool {
        matches!(self.search.pending, Pending::Disconnecting(_))
    }
    pub(crate) fn resume(&mut self, now: u64, peer: &mut Peer) -> Action {
        let Pending::Disconnecting(intent) = self.search.pending else {
            return Action::Idle;
        };
        self.search.pending = Pending::Idle;
        if self.view.status.state != RECONNECTING {
            return Action::Idle;
        }
        self.drive(intent, now, peer)
    }

    pub(crate) fn scan_error(&mut self, error: i32, now: u64) {
        self.search.active = None;
        self.report(SCAN_STAGE, error);
        if self.view.status.state == RECONNECTING {
            self.schedule(now);
        } else if self.view.status.state == SCANNING {
            self.transition(SELECTABLE, SCAN_STAGE, now);
        }
    }

    pub(crate) fn finish_scan(
        &mut self,
        generation: u32,
        error: i32,
        now: u64,
        peer: &mut Peer,
    ) -> bool {
        if self.search.generation != generation {
            return false;
        }
        let Some(mode) = self.search.active.take() else {
            return false;
        };
        if error != 0 {
            self.scan_error(error, now);
            return false;
        }
        if matches!(mode, Scan::Automatic)
            && let Some(device) = self.search.remembered
            && self.search.rows().iter().any(|c| c.peer == device)
        {
            return matches!(
                self.drive(Intent::Select(device), now, peer),
                Action::Connect
            );
        }
        if self.view.status.state == RECONNECTING {
            self.schedule(now);
            self.report(SCAN_STAGE, 0);
        } else if self.view.status.state == SCANNING {
            self.transition(SELECTABLE, SCAN_STAGE, now);
        }
        false
    }
}
