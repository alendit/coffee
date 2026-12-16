//! One database per VFS lease. Only the storage task can lend a statement
//! to a driver operation. Draining revokes all tickets before finalization.
//! An admission may still need its row until it consumes the failing receipt.
#![forbid(unsafe_code)]

use core::{ffi::c_void, ptr::NonNull};
include!(concat!(env!("OUT_DIR"), "/database_commands.rs"));

pub(super) type Handle = Option<NonNull<c_void>>;
const COUNT: usize = 30; // 25 retained statements plus five nested queries.
const EMPTY: u8 = 0;
const STARTING: u8 = 1;
const CONNECTED: u8 = 2;
const DRAINING: u8 = 3;
const CLOSING: u8 = 4;
const STOPPED: u8 = 5;

#[repr(C)]
struct Slot {
    statement: Handle,
    ticket: u32,
}

#[repr(C)]
pub(super) struct Session {
    heap: Handle,
    connection: Handle,
    scratch: Handle,
    slots: [Slot; COUNT],
    phase: u8,
    applying: u8,
    batch: u8,
    cursor: u8,
}

const _: () = assert!(
    size_of::<Session>() <= 68 * size_of::<usize>() && align_of::<Session>() <= align_of::<usize>()
);

// This borrow cannot cross a task boundary or overlap a mutable borrow of
// the session. Only the driver adapter converts it to a SQLite ABI argument.
pub(super) struct Statement<'db>(&'db NonNull<c_void>);

impl Statement<'_> {
    pub(super) fn driver(&self) -> NonNull<c_void> {
        *self.0
    }
}

impl Session {
    pub(super) fn register(&mut self, statement: NonNull<c_void>) -> Option<u32> {
        if self.phase != CONNECTED {
            return None;
        }
        let (index, slot) = self
            .slots
            .iter_mut()
            .enumerate()
            .find(|(_, s)| s.statement.is_none())?;
        // Reserve zero for "no statement". A retired ticket never indexes a
        // replacement even if SQLite reuses the same allocation.
        slot.ticket = (slot.ticket & !31).wrapping_add(32) | (index as u32 + 1);
        slot.statement = Some(statement);
        Some(slot.ticket)
    }

    fn index(ticket: u32) -> usize {
        ((ticket & 31) as usize).wrapping_sub(1)
    }

    pub(super) fn borrow(&self, ticket: u32) -> Option<Statement<'_>> {
        if self.phase != CONNECTED {
            return None;
        }
        let slot = self.slots.get(Self::index(ticket))?;
        if ticket != slot.ticket {
            return None;
        }
        Some(Statement(slot.statement.as_ref()?))
    }

    pub(super) fn retire(&mut self, ticket: u32) -> Handle {
        let slot = self.slots.get_mut(Self::index(ticket))?;
        if ticket != slot.ticket {
            return None;
        }
        slot.statement.take()
    }

    pub(super) fn attach(&mut self, op: u8, value: Handle) -> bool {
        match op {
            ACQUIRE_HEAP if self.phase == EMPTY && value.is_some() => {
                self.heap = value;
                self.phase = STARTING;
            }
            ATTACH if self.phase == STARTING => {
                self.connection = value;
                if value.is_some() {
                    self.phase = CONNECTED;
                }
            }
            STAGE if self.phase == CONNECTED && self.scratch.is_none() => self.scratch = value,
            _ => return false,
        }
        true
    }

    pub(super) fn resource(&mut self, op: u8) -> Handle {
        match op {
            CONNECTION if self.phase == CONNECTED => self.connection,
            SCRATCH if self.phase == CONNECTED || self.applying != 0 => self.scratch,
            FINALIZE if self.phase == DRAINING => {
                while let Some(slot) = self.slots.get_mut(usize::from(self.cursor)) {
                    self.cursor = self.cursor.wrapping_add(1);
                    if let Some(ptr) = slot.statement.take() {
                        return Some(ptr);
                    }
                }
                self.phase = CLOSING;
                None
            }
            RELEASE_STAGE if self.phase >= CLOSING && self.applying == 0 => self.scratch.take(),
            DISCONNECT if self.phase == CLOSING => self.connection,
            HEAP if self.phase == STOPPED => self.heap.take(),
            _ => None,
        }
    }

    pub(super) fn event(&mut self, op: u8, code: i32, rollback: i32) -> bool {
        // Extended SQLite codes retain their primary result in the low byte.
        const fn fatal(rc: i32) -> bool {
            matches!(rc & 255, 10 | 11 | 13 | 26)
        }
        match op {
            ADMIT if self.phase == CONNECTED && self.scratch.is_some() && self.applying == 0 => {
                self.applying = 1
            }
            RETURN => self.applying = 0,
            PENDING => return self.phase == CONNECTED && self.batch != 0,
            BATCH if self.phase == CONNECTED && code == 0 => self.batch = 1,
            FLUSH if self.phase == CONNECTED && self.batch != 0 => self.batch = 0,
            COMMITTED => return code != 0 && self.phase == CONNECTED,
            ROLLBACK_RESULT => {
                self.batch = 0;
                return rollback != 0 || fatal(code);
            }
            FAILED => return fatal(code),
            CLOSE | INVALIDATE if self.phase == CONNECTED || self.phase == STARTING => {
                self.phase = DRAINING;
                self.batch = 0;
            }
            RETRY => return self.phase == CLOSING && self.applying == 0,
            CLOSED if self.phase == CLOSING && code == 0 => self.connection = None,
            STOP if self.phase == CLOSING && self.connection.is_none() && code == 0 => {
                self.phase = STOPPED
            }
            RELEASE => {
                return self.applying == 0
                    && self.phase == STOPPED
                    && self.heap.is_none()
                    && self.scratch.is_none();
            }
            CLOSE if self.phase == CLOSING => return true,
            _ => return false,
        }
        true
    }
}
