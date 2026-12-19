//! The handle is reusable. Every transition also checks the attempt
//! generation. A GAP disconnect fences publication before queue delivery.
#![forbid(unsafe_code)]
use super::{FAILED, Owner, READY};
use crate::scale::{Live, Snapshot};

pub(crate) struct Link {
    live: Live,
    handle: u16,
    disconnecting: bool,
    terminating: bool,
}

#[repr(C)]
pub(crate) struct View {
    generation: u32,
    sequence: u32,
    handle: u16,
    connected: bool,
    disconnecting: bool,
    terminating: bool,
    ready: bool,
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
        handle: u16::MAX,
        disconnecting: false,
        terminating: false,
    };

    pub(crate) fn reset(&mut self) {
        self.live.disconnect();
        self.handle = u16::MAX;
        self.disconnecting = false;
        self.terminating = false;
    }

    pub(crate) fn matches(&self, handle: u16, generation: u32) -> bool {
        self.live.connected && self.handle == handle && self.live.generation == generation
    }

    pub(crate) fn fence(&mut self, handle: u16, generation: u32) -> bool {
        if !self.matches(handle, generation) {
            return false;
        }
        self.disconnecting = true;
        self.live.invalidate();
        true
    }

    pub(crate) fn available(&self, handle: u16, generation: u32) -> bool {
        self.matches(handle, generation) && !self.disconnecting && !self.terminating
    }
}

impl Owner {
    fn ready(&self) -> bool {
        self.view.status.state == READY && !self.link.disconnecting
    }

    pub(crate) fn link_view(&self) -> View {
        let link = &self.link;
        View {
            generation: link.live.generation,
            sequence: link.live.sample.sequence,
            handle: link.handle,
            connected: link.live.connected,
            disconnecting: link.disconnecting,
            terminating: link.terminating,
            ready: self.ready(),
        }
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
            self.link = Link {
                live: Live::connected(generation),
                handle,
                ..Link::NEW
            };
            self.cancel();
        }
        true
    }

    pub(crate) fn disconnected(&mut self, handle: u16, generation: u32) -> bool {
        if !self.link.matches(handle, generation) {
            return false;
        }
        self.connected = None;
        self.link.reset();
        true
    }

    pub(crate) fn recover_link(&mut self, error: i32, now: u64, retry: bool) -> Recovery {
        if self.view.status.state == FAILED {
            return Recovery::Ignore;
        }
        if !self.reconnect(error, now) {
            self.link.reset();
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
