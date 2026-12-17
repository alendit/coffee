//! A single HTTP body. The receiver can fill at most two leased blocks.
//! Each published block is complete, including the bytes prefetched by HTTP.
#![forbid(unsafe_code)]
use core::{
    ffi::CStr,
    sync::atomic::{
        AtomicU32,
        Ordering::{AcqRel, Acquire, Release},
    },
};
include!(concat!(env!("OUT_DIR"), "/stream.rs"));

const BLOCK: u32 = 64 * 1024;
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

    pub(super) fn receive(&self, service: impl Fn(u8, &mut Read, &mut u64) -> i32) {
        let mut reader = Reader::default();
        let mut read = Read::default();
        let mut now = 0;
        service(0, &mut read, &mut now);
        self.init(&mut reader, now);
        let mut result = 0;
        loop {
            let op = reader.next(self, &mut read, result, now);
            result = service(op, &mut read, &mut now);
            if op == DONE {
                return;
            }
        }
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
#[repr(C)]
pub(super) struct Read {
    slot: i32,
    offset: u32,
    length: u32,
}

impl Reader {
    pub(super) fn next(&mut self, body: &Body, read: &mut Read, receipt: i32, now: u64) -> u8 {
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
