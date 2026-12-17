//! One database per VFS lease. Only the storage task can lend a statement
//! to a driver operation. Draining revokes all tickets before finalization.
//! An admission may still need its row until it consumes the failing receipt.
#![forbid(unsafe_code)]

use core::{ffi::c_void, ptr::NonNull};
include!(concat!(env!("OUT_DIR"), "/database_commands.rs"));

pub(super) type Handle = Option<NonNull<c_void>>;
use super::queries::{self, Query};
const COUNT: usize = 5; // Temporary tickets for the remaining native reads.
const EMPTY: u8 = 0;
const STARTING: u8 = 1;
const CONNECTED: u8 = 2;
const CLOSING: u8 = 4;
const STOPPED: u8 = 5;

#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
enum Transaction {
    Idle = 0,
    Readings,
    Write,
}

pub(super) const fn fatal(rc: i32) -> bool {
    // Primary error in the low byte, even with extended codes enabled.
    matches!(rc & 255, 10 | 11 | 13 | 26)
}

struct Slot {
    statement: Handle,
    ticket: u32,
}

pub(super) struct Session {
    owner: Handle,
    heap: Handle,
    heap_bytes: i32,
    connection: Handle,
    scratch: Handle,
    cached: [Handle; queries::COUNT],
    slots: [Slot; COUNT],
    phase: u8,
    applying: u8,
    transaction: Transaction,
}

// This borrow cannot cross a task boundary or overlap a mutable borrow of
// the session. Only the driver adapter converts it to a SQLite ABI argument.
pub(super) struct Statement<'db>(&'db NonNull<c_void>);

impl Statement<'_> {
    pub(super) fn driver(&self) -> NonNull<c_void> {
        *self.0
    }
}

impl Session {
    pub(super) const fn new() -> Self {
        Self {
            owner: None,
            heap: None,
            heap_bytes: 0,
            connection: None,
            scratch: None,
            cached: [None; queries::COUNT],
            slots: [const {
                Slot {
                    statement: None,
                    ticket: 0,
                }
            }; COUNT],
            phase: EMPTY,
            applying: 0,
            transaction: Transaction::Idle,
        }
    }

    pub(super) fn acquire(&mut self, store: NonNull<c_void>) {
        self.owner = Some(store);
    }

    pub(super) fn owns(&self, store: Handle) -> bool {
        store.is_some() && self.owner == store
    }

    pub(super) fn release(&mut self) -> bool {
        // Initial path validation can fail before SQLite is initialized.
        // During teardown, revoke the task lease only after every loan
        // has ended and SQLite has returned the heap.
        if self.applying != 0
            || !matches!(self.phase, EMPTY | STOPPED)
            || self.heap.is_some()
            || self.scratch.is_some()
            || self.connection.is_some()
        {
            return false;
        }
        self.owner = None;
        self.phase = EMPTY;
        true
    }

    pub(super) fn install(&mut self, query: Query, ptr: NonNull<c_void>) -> bool {
        if self.phase != CONNECTED || self.scratch.is_none() {
            return false;
        }
        let Some(slot) = self.cached.get_mut(query as usize) else {
            return false;
        };
        if slot.is_some() {
            return false;
        }
        *slot = Some(ptr);
        true
    }

    pub(super) fn cached(&self, query: Query) -> Option<Statement<'_>> {
        if self.phase != CONNECTED {
            return None;
        }
        Some(Statement(self.cached.get(query as usize)?.as_ref()?))
    }

    // A one-shot statement is lent directly under the live session.
    // It never needs a ticket or a slot in the long-lived cache.
    pub(super) fn temporary<'a>(&'a self, ptr: &'a NonNull<c_void>) -> Option<Statement<'a>> {
        self.connection()?;
        Some(Statement(ptr))
    }

    pub(super) fn register(&mut self, statement: NonNull<c_void>) -> Option<u32> {
        if self.phase != CONNECTED {
            return None;
        }
        let (index, slot) = self
            .slots
            .iter_mut()
            .enumerate()
            .find(|(_, s)| s.statement.is_none() && s.ticket <= u32::MAX - 32)?;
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

    pub(super) fn reserve(&mut self, heap: NonNull<c_void>, bytes: i32) -> bool {
        if self.phase != EMPTY {
            return false;
        }
        self.heap = Some(heap);
        self.heap_bytes = bytes;
        self.phase = STARTING;
        true
    }
    pub(super) fn initializing(&self) -> Option<(NonNull<c_void>, i32)> {
        (self.phase == STARTING).then_some((self.heap?, self.heap_bytes))
    }
    pub(super) fn attach(&mut self, value: Handle) -> bool {
        if self.phase != STARTING {
            return false;
        }
        self.connection = value;
        if value.is_some() {
            self.phase = CONNECTED;
        }
        true
    }
    pub(super) fn install_stage(&mut self, value: NonNull<c_void>) -> bool {
        if self.phase != CONNECTED || self.scratch.is_some() {
            return false;
        }
        self.scratch = Some(value);
        true
    }
    pub(super) fn connection(&self) -> Handle {
        if self.phase == CONNECTED {
            self.connection
        } else {
            None
        }
    }
    pub(super) fn available_stage(&self) -> Handle {
        if self.phase == CONNECTED && self.applying == 0 {
            self.scratch
        } else {
            None
        }
    }

    // A durable write starts only after the open readings batch commits.
    // Preserve the first failure across cleanup, including an error from
    // COMMIT itself. Rollback failure always revokes the connection.
    pub(super) fn transaction(
        &mut self,
        request: u8,
        previous: u8,
        code: &mut i32,
        receipt: i32,
        autocommit: bool,
    ) -> u8 {
        use Transaction::*;
        const MISUSE: i32 = 21;
        if self.phase != CONNECTED {
            if *code == 0 && request != FLUSH {
                *code = MISUSE;
            }
            return DONE;
        }
        let active = self.transaction;
        match previous {
            REQUEST => match (request, active) {
                (BATCH, Idle) => OPEN_BATCH,
                (BATCH, Readings) | (FLUSH, Idle) => DONE,
                (BEGIN | FLUSH, Readings) => COMMIT_BATCH,
                (BEGIN, Idle) => OPEN_WRITE,
                (COMMIT, Write) => COMMIT_WRITE,
                (ABORT_FINAL, Write) if autocommit => {
                    // SQLite has already undone this statement's transaction.
                    self.transaction = Idle;
                    if fatal(*code) { INVALIDATE } else { DONE }
                }
                (ABORT_BATCH, Readings) | (ABORT_FINAL, Write) | (ABORT, Write | Readings) => UNDO,
                (ABORT_BATCH, _) => DONE,
                _ => {
                    *code = MISUSE;
                    INVALIDATE
                }
            },
            OPEN_BATCH | OPEN_WRITE => {
                *code = receipt;
                if receipt == 0 {
                    self.transaction = if previous == OPEN_BATCH {
                        Readings
                    } else {
                        Write
                    };
                }
                if fatal(receipt) { INVALIDATE } else { DONE }
            }
            COMMIT_BATCH | COMMIT_WRITE => {
                *code = receipt;
                if receipt != 0 {
                    return UNDO;
                }
                self.transaction = Idle;
                if previous == COMMIT_BATCH && request == BEGIN {
                    OPEN_WRITE
                } else {
                    DONE
                }
            }
            UNDO => {
                self.transaction = Idle;
                if receipt != 0 || fatal(*code) {
                    INVALIDATE
                } else {
                    DONE
                }
            }
            _ => {
                *code = MISUSE;
                INVALIDATE
            }
        }
    }

    pub(super) fn retry(&self) -> bool {
        self.phase == CLOSING && self.applying == 0
    }

    pub(super) fn busy(&self) -> bool {
        self.applying != 0
    }
    pub(super) fn admit(&mut self) -> bool {
        if self.phase != CONNECTED || self.scratch.is_none() || self.applying != 0 {
            return false;
        }
        self.applying = 1;
        true
    }
}

// These values are consumed by the driver while the unique task loan is
// held. There is no operation to withdraw a resource over the C interface.
pub(super) enum Cleanup {
    Revoke,
    Finalize(NonNull<c_void>),
    ReleaseStage(NonNull<c_void>),
    Close(NonNull<c_void>),
    Shutdown,
    ReleaseHeap(NonNull<c_void>),
    Report(&'static core::ffi::CStr),
}

impl Session {
    fn release_stage(&mut self, driver: &mut impl FnMut(Cleanup) -> i32) {
        if self.applying == 0 {
            if let Some(stage) = self.scratch.take() {
                driver(Cleanup::ReleaseStage(stage));
            }
        }
    }

    pub(super) fn finish_admission(&mut self, mut driver: impl FnMut(Cleanup) -> i32) -> bool {
        if self.applying == 0 {
            return false;
        }
        self.applying = 0;
        if matches!(self.phase, CLOSING | STOPPED) {
            self.release_stage(&mut driver);
            return self.release();
        }
        false
    }

    /// The whole teardown is one loan, even across sqlite3_close hooks.
    /// After a failure only the still-owned resources participate in retry.
    pub(super) fn drain(&mut self, mut driver: impl FnMut(Cleanup) -> i32) -> bool {
        match self.phase {
            CONNECTED | STARTING => {
                self.phase = CLOSING;
                self.transaction = Transaction::Idle;
                driver(Cleanup::Revoke);
                for slot in &mut self.cached {
                    if let Some(stmt) = slot.take() {
                        driver(Cleanup::Finalize(stmt));
                    }
                }
                for slot in &mut self.slots {
                    if let Some(stmt) = slot.statement.take() {
                        driver(Cleanup::Finalize(stmt));
                    }
                }
                self.release_stage(&mut driver);
            }
            CLOSING if self.applying == 0 => (),
            _ => return false,
        }
        if let Some(db) = self.connection {
            if driver(Cleanup::Close(db)) != 0 {
                driver(Cleanup::Report(c"SQLite close pending"));
                return false;
            }
            self.connection = None;
        }
        if driver(Cleanup::Shutdown) != 0 {
            driver(Cleanup::Report(c"SQLite shutdown pending"));
            return false;
        }
        self.phase = STOPPED;
        if let Some(heap) = self.heap.take() {
            driver(Cleanup::ReleaseHeap(heap));
        }
        self.release()
    }
}

impl super::sqlite_adapter::Store {
    /// Keep the transaction and its result inside the task. Release the
    /// SQLite loan before any error reporting, invalidation or teardown.
    pub(super) fn transaction(&mut self, request: u8, mut code: i32) -> i32 {
        let autocommit = request == ABORT_FINAL && self.autocommit();
        let mut previous = REQUEST;
        let mut receipt = 0;
        loop {
            let Some(op) = self.advance(request, previous, &mut code, receipt, autocommit) else {
                // A failed operation may have disposed the connection.
                // A stale task cannot modify its successor's diagnostics.
                return if request == FLUSH || code != 0 {
                    code
                } else {
                    21
                };
            };
            let (sql, label) = match op {
                OPEN_BATCH => (c"BEGIN", Some(c"begin TEMP shot readings")),
                OPEN_WRITE => (c"BEGIN IMMEDIATE", Some(c"begin transaction")),
                COMMIT_BATCH => (c"COMMIT", Some(c"commit TEMP readings")),
                COMMIT_WRITE => (c"COMMIT", Some(c"commit")),
                UNDO => (c"ROLLBACK", None),
                DONE => return code,
                _ => {
                    if !self.has_error() {
                        self.error(c"transaction failed; SQLite connection closed", code);
                    }
                    self.drain();
                    return if op == INVALIDATE { code } else { 21 };
                }
            };
            receipt = self.exec(sql);
            // Rollback must preserve the first failing operation.
            if let Some(operation) = label.filter(|_| receipt != 0) {
                self.record(operation, receipt);
            }
            previous = op;
        }
    }
}
