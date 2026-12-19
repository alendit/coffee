//! The handle is reusable. Every transition also checks the attempt
//! generation. A GAP disconnect fences publication before queue delivery.
#![forbid(unsafe_code)]
use super::{FAILED, Owner, READY};
use crate::{
    scale::{Live, Snapshot, gatt::Evidence, timer},
    snapshots::RadioHandles,
};

#[derive(PartialEq, Clone, Copy)]
#[repr(u8)]
pub(crate) enum Phase {
    None,
    Mtu,
    Service,
    Characteristics,
    Descriptor,
    Subscribe,
    Ready,
}

pub(crate) struct Link {
    evidence: Evidence,
    live: Live,
    pub(super) phase: Phase,
    handles: RadioHandles,
    ready_us: u64,
    handle: u16,
    disconnecting: bool,
    terminating: bool,
}

#[repr(C)]
pub(crate) struct View {
    pub(in crate::scale) generation: u32,
    pub(in crate::scale) sequence: u32,
    pub(in crate::scale) handle: u16,
    pub(in crate::scale) command: u16,
    pub(in crate::scale) connected: bool,
    disconnecting: bool,
    pub(in crate::scale) terminating: bool,
    pub(in crate::scale) ready: bool,
}

#[repr(u8)]
pub(crate) enum Recovery {
    Ignore,
    Reset,
    Wait,
    Terminate,
    Retry,
}

impl Link {
    pub(crate) const NEW: Self = Self {
        live: Live::EMPTY,
        evidence: Evidence::EMPTY,
        phase: Phase::None,
        handles: RadioHandles::EMPTY,
        ready_us: 0,
        handle: u16::MAX,
        disconnecting: false,
        terminating: false,
    };

    pub(crate) fn reset(&mut self) {
        self.live.disconnect();
        *self = Self {
            live: self.live,
            ..Self::NEW
        };
    }

    pub(super) fn discover(&mut self, stage: u32) {
        self.phase = match stage {
            super::SERVICE => Phase::Service,
            9 => Phase::Characteristics,
            super::CCCD => Phase::Descriptor,
            _ => self.phase,
        };
    }

    pub(crate) fn publish_handles(&mut self, handles: &RadioHandles) {
        self.handles = *handles;
    }

    pub(crate) fn stream_ready(&mut self, received: u64) -> u16 {
        self.phase = Phase::Ready;
        self.ready_us = received;
        self.handles.cccd
    }

    pub(crate) fn status(&self) -> (Phase, RadioHandles, u64) {
        (self.phase, self.handles, self.ready_us)
    }

    pub(super) fn on_handle(&self, connection: u16) -> bool {
        self.handle == connection
    }

    pub(super) fn route(
        &self,
        ready: bool,
        generation: u32,
        connection: u16,
        attribute: u16,
        present: bool,
    ) -> u32 {
        crate::scale::gatt::coffee_scale_notification_route(
            ready && self.live.connected && self.live.generation == generation,
            self.handle,
            self.handles.notify,
            connection,
            attribute,
            present,
        )
    }

    pub(crate) fn matches(&self, handle: u16, generation: u32) -> bool {
        self.live.connected && self.handle == handle && self.live.generation == generation
    }

    pub(crate) fn fence(&mut self, handle: u16, generation: u32) -> bool {
        if !self.matches(handle, generation) {
            return false;
        }
        self.disconnecting = true;
        self.begin_mtu();
        self.live.invalidate();
        true
    }

    pub(super) fn begin_mtu(&mut self) {
        self.evidence = Evidence::EMPTY;
    }

    pub(crate) fn peer_mtu(&self, handle: u16, generation: u32, att: u16) -> (u16, u64) {
        self.evidence.peer(handle, generation, att)
    }

    fn available(&self, handle: u16, generation: u32) -> bool {
        self.matches(handle, generation) && !self.disconnecting && !self.terminating
    }
}

impl Owner {
    pub(super) fn ready(&self) -> bool {
        self.view.status.state == READY && !self.link.disconnecting
    }

    pub(in crate::scale) fn diagnostic_current(
        &self,
        handle: u16,
        generation: u32,
        pending: bool,
    ) -> bool {
        let link = &self.link;
        (link.handle == handle
            && link.live.generation == generation
            && (link.live.connected || link.disconnecting || link.terminating))
            || (pending && self.current(generation))
    }

    pub(crate) fn link_view(&self) -> View {
        let link = &self.link;
        View {
            generation: link.live.generation,
            sequence: link.live.sample.sequence,
            handle: link.handle,
            command: link.handles.command,
            connected: link.live.connected,
            disconnecting: link.disconnecting,
            terminating: link.terminating,
            ready: self.ready(),
        }
    }

    pub(crate) fn timer_link(&self) -> timer::Link {
        let link = &self.link;
        let mut output = timer::Link {
            ready_us: link.ready_us,
            generation: link.live.generation,
            kind: 0,
            address: [0; 6],
            ready: false,
        };
        let attached = self.peer(&mut output.kind, &mut output.address);
        output.ready = self.ready()
            && link.live.connected
            && !link.terminating
            && attached
            && link.phase == Phase::Ready
            && link.handles.command != 0;
        output
    }

    pub(crate) fn snapshot(&self) -> Snapshot {
        self.link.live.snapshot(self.ready())
    }

    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    pub(crate) fn publish(&mut self, sample: &Snapshot) -> (Snapshot, Snapshot) {
        let before = self.snapshot();
        self.link.live.accept(self.ready(), sample);
        (before, self.snapshot())
    }

    // GAP may publish an MTU before the manager consumes CONNECT. A stale
    // callback may neither replace the evidence nor clear a newer attempt.
    pub(crate) fn record_mtu(
        &mut self,
        handle: u16,
        generation: u32,
        channel: u16,
        att: u16,
        mtu: u16,
        received: u64,
    ) -> bool {
        if !self.current(generation) && !self.link.available(handle, generation) {
            return false;
        }
        channel == att
            && mtu >= 23
            && self
                .link
                .evidence
                .record(handle, generation, channel, mtu, received)
    }

    pub(crate) fn finish_connection(
        &mut self,
        handle: u16,
        generation: u32,
        success: bool,
    ) -> bool {
        if !self.take(generation, success) {
            return false;
        }
        if success {
            self.probe_clear(true);
            self.link = Link {
                live: Live::connected(generation),
                evidence: self.link.evidence,
                phase: Phase::Mtu,
                handle,
                ..Link::NEW
            };
            self.cancel();
        } else {
            self.link.begin_mtu();
        }
        true
    }

    pub(crate) fn disconnected(
        &mut self,
        handle: u16,
        generation: u32,
        status: i32,
        timer: &mut timer::Owner,
    ) -> bool {
        if !self.link.matches(handle, generation) {
            return false;
        }
        self.probe.disconnect(handle, generation, status);
        timer::coffee_bookoo_timer_connection_lost(Some(timer), generation, status);
        self.connected = None;
        self.link.reset();
        self.probe_clear(true);
        true
    }

    pub(crate) fn recover_link(&mut self, error: i32, now: u64, retry: bool) -> Recovery {
        if self.view.status.state == FAILED {
            return Recovery::Ignore;
        }
        if !self.reconnect(error, now) {
            self.link.reset();
            self.probe_clear(true);
            return Recovery::Reset;
        }
        self.link.live.invalidate();
        if self.link.live.connected {
            self.cancel();
            if self.link.disconnecting || self.link.terminating {
                return Recovery::Wait;
            }
            self.link.terminating = true;
            return Recovery::Terminate;
        }
        self.link.reset();
        self.probe_clear(true);
        if retry {
            self.schedule(now);
        } else {
            self.cancel();
        }
        Recovery::Retry
    }

    pub(crate) fn next_discovery(
        &mut self,
        now: u64,
        peer: &mut super::discovery::Peer,
    ) -> super::discovery::Action {
        use super::discovery::Action;
        let action = self.dequeue(
            now,
            self.link.live.connected,
            self.link.disconnecting || self.link.terminating,
            peer,
        );
        if matches!(action, Action::StopForScan | Action::StopForSelection) {
            self.link.terminating = true;
        }
        action
    }
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
impl Owner {
    pub(in crate::scale) fn overrun(&mut self, timer: &mut timer::Owner, status: i32) {
        self.probe.lost(status);
        timer::coffee_bookoo_timer_connection_lost(Some(timer), self.link.live.generation, status);
    }

    pub(in crate::scale) fn accepts_reply(&self, link: &crate::snapshots::RadioLink) -> bool {
        self.link.matches(link.connection, link.generation) && !self.link.disconnecting
    }

    pub(in crate::scale) fn timer_reply(
        &self,
        link: &crate::snapshots::RadioLink,
        timer: &mut timer::Owner,
    ) {
        let mut kind = 0;
        let mut address = [0; 6];
        if self.accepts_reply(link) && self.peer(&mut kind, &mut address) {
            timer::receipt(
                timer,
                link.generation,
                kind,
                Some(&address),
                0,
                link.status,
                link.received_us,
            );
        }
    }

    pub(in crate::scale) fn tare_reply(
        &self,
        link: &crate::snapshots::RadioLink,
        tare: &mut crate::scale::tare::Tare,
    ) -> Option<(crate::snapshots::TareView, bool)> {
        use crate::snapshots::TareInput;
        if !self.accepts_reply(link) {
            return None;
        }
        tare.receipt(&TareInput {
            generation: link.generation,
            sequence: self.link.live.sample.sequence,
            received_us: link.received_us,
            result: link.status,
            ..TareInput::EMPTY
        })
    }
}
