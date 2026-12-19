//! Queue membership belongs to the supervisor. No worker can take a
//! lease until both sets are complete. Keep partially detached resources
//! across retries, even when the UART driver is the only one left.
#![forbid(unsafe_code)]
use super::*;
use crate::transport::command;

struct Io<'a> {
    board: &'a supervisor::Board<'a>,
    port: u32,
}
impl Io<'_> {
    fn call(&self, op: u8, arg: u32) -> i32 {
        self.board.io(op, self.port, arg, None)
    }
    fn ok(&self, op: u8) -> bool {
        self.call(op, 0) == OK
    }
}
const SET_DEPTH: u8 = EVENT_DEPTH + command::LIMIT;

#[derive(Default, Clone, Copy)]
pub(super) struct Port {
    set: bool,
    commands: bool,
    driver: bool,
    events_joined: bool,
    commands_joined: bool,
    quiesced: bool,
    // A parked task and its semaphores survive deletion of session queues.
    // Lifecycle.workers separately tracks active grants until joined.
    spawned: bool,
}
impl Port {
    pub(super) fn service(&mut self, board: &supervisor::Board<'_>, op: u8, port: u32) -> i32 {
        let io = Io { board, port };
        match op {
            INSTALL_PORT => self.install(&io),
            DELETE_PORT if self.delete(&io) => OK,
            CREATE_WORKER if self.events_joined && self.commands_joined && !self.quiesced => {
                self.grant(&io)
            }
            _ => -1,
        }
    }

    fn grant(&mut self, io: &Io<'_>) -> i32 {
        if !self.spawned {
            if !io.ok(ALLOC_START) {
                return -1;
            }
            if !io.ok(ALLOC_DONE) {
                io.ok(FREE_START);
                return -1;
            }
            // The new worker may immediately wait on the start semaphore.
            // Both handles must already be installed before task creation.
            if !io.ok(SPAWN_WORKER) {
                io.ok(FREE_DONE);
                io.ok(FREE_START);
                return -1;
            }
            self.spawned = true;
        }
        // A failed grant leaves a parked worker available for retry.
        io.call(GRANT_WORKER, 0)
    }

    // Queue allocation is transactional up to command membership.
    // Once joined, all failures must release the set via delete().
    fn install(&mut self, io: &Io<'_>) -> i32 {
        if self.set || self.commands || self.driver || !io.ok(SETUP) || !io.ok(ALLOC_COMMANDS) {
            return -1;
        }
        if !io.ok(ALLOC_SET) {
            io.ok(FREE_COMMANDS);
            return -1;
        }
        if !io.ok(ADD_COMMANDS) {
            io.ok(FREE_SET);
            io.ok(FREE_COMMANDS);
            return -1;
        }
        self.set = true;
        self.commands = true;
        self.commands_joined = true;
        if !io.ok(INSTALL_DRIVER) {
            return INSTALL_PARTIAL;
        }
        self.driver = true;
        if !io.ok(MASK) {
            return INSTALL_PARTIAL;
        }

        // IDF requires an empty queue on attachment. A pending ISR can
        // still add one after masking. Save every event and replay in order.
        let mut saved = 0;
        for _ in 0..=EVENT_DEPTH {
            while saved < u32::from(EVENT_DEPTH) && io.call(TAKE_EVENT, saved) == OK {
                saved += 1;
            }
            if io.ok(EVENTS_EMPTY) && io.ok(ADD_EVENTS) {
                self.events_joined = true;
                break;
            }
        }
        if !self.events_joined || !io.ok(PINS) || !io.ok(INVERT) {
            return INSTALL_PARTIAL;
        }
        for index in 0..saved {
            if io.call(REPLAY, index) != OK {
                return INSTALL_PARTIAL;
            }
        }
        if io.ok(ENABLE) { OK } else { INSTALL_PARTIAL }
    }

    fn drain(&self, io: &Io<'_>) -> bool {
        if self.set {
            for _ in 0..SET_DEPTH {
                match io.call(SELECT_NEXT, 0) {
                    0 => break,
                    1 if self.events_joined && io.ok(TAKE_EVENT) => (),
                    2 if self.commands_joined && io.ok(TAKE_COMMAND) => (),
                    _ => return false,
                }
            }
            if !io.ok(SET_EMPTY) {
                return false;
            }
        }
        // Unattached queues have no matching set notification.
        if self.driver {
            if !self.events_joined {
                for _ in 0..EVENT_DEPTH {
                    if !io.ok(TAKE_EVENT) {
                        break;
                    }
                }
            }
            if !io.ok(EVENTS_EMPTY) {
                return false;
            }
        }
        if self.commands {
            if !self.commands_joined {
                for _ in 0..command::LIMIT {
                    if !io.ok(TAKE_COMMAND) {
                        break;
                    }
                }
            }
            if !io.ok(COMMANDS_EMPTY) {
                return false;
            }
        }
        true
    }

    fn detach(&mut self, io: &Io<'_>) -> bool {
        for _ in 0..4 {
            if !self.drain(io) {
                continue;
            }
            if self.events_joined {
                if !io.ok(EVENTS_EMPTY) || !io.ok(REMOVE_EVENTS) {
                    continue;
                }
                self.events_joined = false;
            }
            if self.commands_joined {
                if !io.ok(COMMANDS_EMPTY) || !io.ok(REMOVE_COMMANDS) {
                    continue;
                }
                self.commands_joined = false;
            }
            if !self.set || io.ok(SET_EMPTY) {
                return true;
            }
        }
        false
    }

    fn delete(&mut self, io: &Io<'_>) -> bool {
        if io.call(DRAIN_STATE, 0) == i32::from(command::WAIT) {
            return false;
        }
        if self.driver && !self.quiesced {
            if !io.ok(MASK) || !io.ok(DISCARD_RX) {
                return false;
            }
            self.quiesced = true;
        }
        if !self.detach(io) || io.call(DRAIN_STATE, 0) != i32::from(command::DONE) {
            return false;
        }
        if self.set {
            if !io.ok(SET_EMPTY) || !io.ok(FREE_SET) {
                return false;
            }
            self.set = false;
        }
        if self.commands {
            if !io.ok(COMMANDS_EMPTY) || !io.ok(FREE_COMMANDS) {
                return false;
            }
            self.commands = false;
        }
        if self.driver && !io.ok(DELETE_DRIVER) {
            return false;
        }
        *self = Self {
            spawned: self.spawned,
            ..Self::default()
        };
        true
    }
}
