//! A single HTTP body. The receiver can fill at most two leased blocks.
//! Each published block is complete, including the bytes prefetched by HTTP.
#![forbid(unsafe_code)]
use super::stream_adapter::{Buffer, Queue, Socket, Task, clock};
use core::{
    ffi::CStr,
    sync::atomic::{
        AtomicU32,
        Ordering::{AcqRel, Acquire, Release},
    },
};

const WAIT: u8 = 1;
const READ: u8 = 2;
const SELECT: u8 = 3;
const SEND: u8 = 4;
const DONE: u8 = 5;

pub(super) const BLOCK: u32 = 64 * 1024;
const IDLE: u32 = 0;
const AVAILABLE: u32 = 1;
const WAITING: u32 = 2;
const FIRST: u32 = 3;
const SECOND: u32 = 4;
const END: u32 = 5;
const STOPPING: u32 = 6;

const TIMEOUT: u32 = 1;
const SHORT: u32 = 2;
const RECEIVE_FAILED: u32 = 3;
const SELECT_FAILED: u32 = 4;

// Only the storage task borrows and releases blocks. The network task
// observes cancellation and publishes at most one terminal error.
pub(super) struct Body {
    phase: AtomicU32,
    total: AtomicU32,
    prefix: AtomicU32,
    failure: AtomicU32,
}

impl Body {
    pub(super) const fn new() -> Self {
        Self {
            phase: AtomicU32::new(IDLE),
            total: AtomicU32::new(0),
            prefix: AtomicU32::new(0),
            failure: AtomicU32::new(0),
        }
    }

    pub(super) fn begin(&self, prefix: usize, total: u32) -> bool {
        if total == 0
            || prefix > total.min(BLOCK) as usize
            || self
                .phase
                .compare_exchange(IDLE, AVAILABLE, AcqRel, Acquire)
                .is_err()
        {
            return false;
        }
        self.failure.store(0, Release);
        self.total.store(total, Release);
        self.prefix.store(prefix as u32, Release);
        true
    }

    fn init(&self, reader: &mut Reader, now: u64) {
        *reader = Reader {
            started: now,
            last: now,
            remaining: self.total.load(Acquire),
            filled: self.prefix.load(Acquire),
            op: 0,
        };
    }
    pub(super) fn wait(&self) -> bool {
        self.phase
            .compare_exchange(AVAILABLE, WAITING, AcqRel, Acquire)
            .is_ok()
    }
    pub(super) fn hold(&self, slot: i32) -> bool {
        let next = match slot {
            0 => FIRST,
            1 => SECOND,
            _ => END,
        };
        self.phase
            .compare_exchange(WAITING, next, AcqRel, Acquire)
            .is_ok()
            && next != END
    }
    pub(super) fn release(&self) -> i32 {
        let phase = self.phase.load(Acquire);
        if matches!(phase, FIRST | SECOND)
            && self
                .phase
                .compare_exchange(phase, AVAILABLE, AcqRel, Acquire)
                .is_ok()
        {
            return (phase - FIRST) as i32;
        }
        -1
    }
    pub(super) fn stop(&self) -> i32 {
        let phase = self.phase.load(Acquire);
        if !matches!(phase, AVAILABLE | FIRST | SECOND | END)
            || self
                .phase
                .compare_exchange(phase, STOPPING, AcqRel, Acquire)
                .is_err()
        {
            return -2;
        }
        match phase {
            FIRST => 0,
            SECOND => 1,
            _ => -1,
        }
    }

    // Only after join (or failure to create a worker) may we reuse the body.
    pub(super) fn finish(&self) -> Option<&'static CStr> {
        let error = match self.failure.load(Acquire) {
            TIMEOUT => Some(c"TCP body receive timed out"),
            SHORT => Some(c"TCP body ended before Content-Length"),
            RECEIVE_FAILED => Some(c"TCP body receive failed"),
            SELECT_FAILED => Some(c"TCP body select failed"),
            _ => None,
        };
        self.phase.store(IDLE, Release);
        error
    }
    fn fail(&self, reason: u32) -> u8 {
        self.failure.store(reason, Release);
        DONE
    }
}

#[derive(Default)]
struct Reader {
    started: u64,
    last: u64,
    remaining: u32,
    filled: u32,
    op: u8,
}

#[derive(Default)]
struct Read {
    slot: i32,
    offset: u32,
    length: u32,
}

impl Reader {
    fn next(&mut self, body: &Body, read: &mut Read, receipt: i32, now: u64) -> u8 {
        self.op = self.advance(body, read, receipt, now);
        self.op
    }

    fn advance(&mut self, body: &Body, read: &mut Read, receipt: i32, now: u64) -> u8 {
        if body.phase.load(Acquire) == STOPPING {
            return DONE;
        }
        let wanted = self.remaining.min(BLOCK);
        match self.op {
            0 => return WAIT,
            WAIT if receipt < 0 => return WAIT,
            WAIT if receipt <= 1 => read.slot = receipt,
            READ if receipt == 0 => return body.fail(SHORT),
            READ if receipt == -1 => return SELECT,
            READ if receipt > 0 && receipt as u32 <= wanted - self.filled => {
                self.filled += receipt as u32;
                self.last = now;
            }
            SELECT if receipt < 0 => return body.fail(SELECT_FAILED),
            SELECT => {}
            SEND => {
                self.remaining -= self.filled;
                self.filled = 0;
                return if self.remaining == 0 { DONE } else { WAIT };
            }
            _ => return body.fail(RECEIVE_FAILED),
        }
        if self.filled == wanted {
            read.length = self.filled;
            return SEND;
        }
        if now.saturating_sub(self.started) > 120_000_000
            || now.saturating_sub(self.last) > 10_000_000
        {
            return body.fail(TIMEOUT);
        }
        read.offset = self.filled;
        read.length = wanted - self.filled;
        READ
    }
}

/// Queue entries transfer the exclusive right to fill or inspect a block.
/// Available holds slot numbers. Ready holds (length << 1) | slot or -1.
/// Its extra entry admits the terminal marker even after abandonment.
pub(super) struct Transfer {
    owner: Task,
    socket: Socket,
    available: Queue,
    ready: Queue,
    joined: Queue,
    blocks: [Buffer; 2],
}

impl Transfer {
    pub(super) fn open(owner: Task, socket: i32, prefix: &[u8]) -> Option<Self> {
        let socket = Socket::borrow(socket)?;
        let available = Queue::new(2)?;
        let ready = Queue::new(3)?;
        let joined = Queue::new(1)?;
        let first = Buffer::new(prefix)?;
        let second = Buffer::new(&[])?;
        if !available.offer(0) || !available.offer(1) {
            return None;
        }
        Some(Self {
            owner,
            socket,
            available,
            ready,
            joined,
            blocks: [first, second],
        })
    }

    pub(super) fn owns(&self, task: Task) -> bool {
        self.owner == task
    }

    pub(super) fn receive(&self, body: &Body) {
        let mut reader = Reader::default();
        let mut read = Read::default();
        let mut now = clock();
        body.init(&mut reader, now);
        let mut receipt = 0;
        loop {
            let op = reader.next(body, &mut read, receipt, now);
            receipt = match op {
                WAIT => self.available.take(100).unwrap_or(-1),
                READ => match self.blocks.get(read.slot as usize) {
                    Some(block) => block.read(&self.socket, read.offset, read.length),
                    None => -2,
                },
                SELECT => self.socket.select(),
                SEND => {
                    self.ready.send(((read.length as i32) << 1) | read.slot);
                    0
                }
                _ => break,
            };
            now = clock();
        }
        self.ready.send(-1);
        self.joined.send(1);
    }

    pub(super) fn next<'a>(&'a self, body: &Body) -> Option<(&'a Buffer, usize)> {
        if !body.wait() {
            return None;
        }
        let message = self.ready.wait();
        let slot = if message < 0 { -1 } else { message & 1 };
        if !body.hold(slot) {
            return None;
        }
        Some((self.blocks.get(slot as usize)?, (message >> 1) as usize))
    }

    fn give_back(&self, slot: i32) {
        if slot >= 0 {
            // The producer cannot be holding this slot, so a queue with
            // room for both leases always admits it without blocking.
            self.available.offer(slot);
        }
    }

    pub(super) fn release(&self, body: &Body) {
        self.give_back(body.release());
    }

    pub(super) fn stop(&self, body: &Body) -> bool {
        let slot = body.stop();
        if slot == -2 {
            return false;
        }
        self.give_back(slot);
        self.joined.wait() == 1
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn short_reads_reset_idle_but_never_the_overall_deadline() {
        let body = Body::new();
        assert!(body.begin(0, 100));
        let mut reader = Reader {
            started: 0,
            last: 0,
            remaining: 0,
            filled: 0,
            op: 0,
        };
        let mut read = Read {
            slot: 0,
            offset: 0,
            length: 0,
        };
        body.init(&mut reader, 0);
        assert_eq!(reader.next(&body, &mut read, 0, 0), WAIT);
        assert_eq!(reader.next(&body, &mut read, 0, 0), READ);
        for i in 1..=12 {
            assert_eq!(reader.next(&body, &mut read, 1, i * 10_000_000), READ);
        }
        assert_eq!(reader.next(&body, &mut read, 1, 120_000_001), DONE);
        assert_eq!(body.finish(), Some(c"TCP body receive timed out"));
        assert!(body.begin(0, 10));
        body.init(&mut reader, 0);
        assert_eq!(reader.next(&body, &mut read, 0, 0), WAIT);
        assert_eq!(reader.next(&body, &mut read, 0, 10_000_001), DONE);
        assert_eq!(body.finish(), Some(c"TCP body receive timed out"));
    }
}
