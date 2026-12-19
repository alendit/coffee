//! A probe belongs to one connection and one explicit request. Terminal
//! results remain visible across reconnect until the next successful enqueue.
#![forbid(unsafe_code)]
use super::lifecycle::{Owner, link::View};

const QUEUED: u32 = 1;
const PENDING: u32 = 2;
const COMPLETE: u32 = 3;
const FAILED: u32 = 4;
const UNKNOWN: u32 = 5;
const COMMAND: u32 = 2;

#[derive(Clone, Copy)]
#[repr(C)]
pub(super) struct Probe {
    kind: u32,
    state: u32,
    id: u32,
    generation: u32,
    conn: u16,
    status: i32,
    value: u16,
}
const _: () = assert!(size_of::<Probe>() == 28);

impl Probe {
    pub(super) const EMPTY: Self = Self {
        kind: 0,
        state: 0,
        id: 0,
        generation: 0,
        conn: 0,
        status: 0,
        value: 0,
    };
    pub(super) fn busy(&self) -> bool {
        matches!(self.state, QUEUED | PENDING)
    }
    pub(super) fn generation(&self, id: u32, conn: u16) -> u32 {
        if self.state == PENDING && self.id == id && self.conn == conn {
            self.generation
        } else {
            0
        }
    }
    pub(super) fn matches(&self, id: u32, conn: u16, generation: u32) -> bool {
        generation != 0 && self.generation(id, conn) == generation
    }
    pub(super) fn reject(&mut self, id: u32, status: i32) {
        if self.id == id && self.state == QUEUED {
            self.state = FAILED;
            self.status = status;
        }
    }
    pub(super) fn disconnect(&mut self, conn: u16, generation: u32, status: i32) {
        if self.matches(self.id, conn, generation) {
            self.lost(status);
        }
    }
    pub(super) fn lost(&mut self, status: i32) {
        if self.state == PENDING {
            self.state = UNKNOWN;
            self.status = status;
        }
    }
    pub(super) fn finish(
        &mut self,
        id: u32,
        conn: u16,
        generation: u32,
        status: i32,
        value: u16,
    ) -> bool {
        if !self.matches(id, conn, generation) {
            return false;
        }
        self.state = if status == 0 { COMPLETE } else { FAILED };
        self.status = status;
        self.value = value;
        true
    }
}

impl Owner {
    // The adapter holds owner_mux between preview and commit, including
    // the nonblocking queue send. A full queue consumes neither an ID nor
    // the last completed result.
    pub(super) fn probe_request(&self, kind: u32, available: bool) -> Option<u32> {
        let v = self.link_view();
        if !available
            || !v.ready
            || !v.connected
            || v.terminating
            || self.search.queued()
            || !matches!(kind, 1 | COMMAND)
        {
            return None;
        }
        Some(if self.probe.busy() {
            0
        } else {
            self.probe.id.wrapping_add(1).max(1)
        })
    }
    pub(super) fn probe_commit(&mut self, kind: u32, id: u32) {
        if id == 0 || self.probe_request(kind, true) != Some(id) {
            return;
        }
        let v = self.link_view();
        self.probe = Probe {
            kind,
            id,
            state: QUEUED,
            conn: v.handle,
            generation: v.generation,
            ..Probe::EMPTY
        };
        if kind == COMMAND {
            self.probe_cccd = 0;
        }
    }
    pub(super) fn probe_start(
        &mut self,
        kind: u32,
        id: u32,
        available: bool,
        error: i32,
    ) -> Option<View> {
        let v = self.link_view();
        let p = &mut self.probe;
        if available
            && v.ready
            && v.connected
            && p.state == QUEUED
            && p.id == id
            && p.kind == kind
            && p.conn == v.handle
            && p.generation == v.generation
        {
            p.state = PENDING;
            Some(v)
        } else {
            p.reject(id, error);
            None
        }
    }
    pub(super) fn update_handles(&mut self, handles: &crate::snapshots::RadioHandles) {
        self.link.publish_handles(handles);
        if handles.mtu != 0 {
            self.probe_mtu = handles.mtu;
        }
    }
    pub(super) fn probe_clear(&mut self, reset_descriptor: bool) {
        self.probe_mtu = 0;
        if reset_descriptor {
            self.probe_cccd = 0;
        }
    }
    pub(super) fn probe_descriptor(&mut self, id: u32, conn: u16, generation: u32, handle: u16) {
        if self.probe_event(COMMAND, id, conn, generation) {
            self.probe_cccd = handle;
        }
    }
    pub(super) fn probe_event(&self, kind: u32, id: u32, conn: u16, generation: u32) -> bool {
        let v = self.link_view();
        v.ready
            && v.connected
            && v.handle == conn
            && v.generation == generation
            && self.probe.kind == kind
            && self.probe.matches(id, conn, generation)
    }
}
