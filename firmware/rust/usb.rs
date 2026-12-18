//! A reader borrows no VM memory. An empty ring permits one USB poll.
//! If that poll produced no data, yield to the VM or, during an update,
//! amortize a scheduler tick over four consecutive misses.
#![forbid(unsafe_code)]
use crate::snapshots::UsbBulkReadStats;

include!(concat!(env!("OUT_DIR"), "/drain.rs"));

pub(super) struct Reader {
    started: u64,
    length: u32,
    timeout: u32,
    received: u32,
    empty: u8,
    polled: bool,
    update: bool,
}

impl Reader {
    pub(super) fn new(started: u64, length: u32, timeout: u32, update: bool) -> Self {
        Self {
            started,
            length,
            timeout,
            update,
            received: 0,
            empty: 0,
            polled: false,
        }
    }

    pub(super) fn received(&self) -> u32 {
        self.received
    }

    pub(super) fn read(
        &mut self,
        count: u32,
        now: u64,
        stats: Option<&mut UsbBulkReadStats>,
    ) -> u8 {
        if count > self.length - self.received {
            return DONE;
        }
        if count != 0 {
            self.received += count;
            self.polled = false;
            self.empty = 0;
            if let Some(s) = stats {
                s.bytes_read = s.bytes_read.wrapping_add(u64::from(count));
            }
            return if self.received == self.length {
                DONE
            } else {
                MORE
            };
        }
        if now.wrapping_sub(self.started) >= u64::from(self.timeout) {
            return DONE;
        }
        if !self.polled {
            self.polled = true;
            if let Some(s) = stats {
                s.poll_count = s.poll_count.wrapping_add(1);
            }
            return POLL;
        }
        self.polled = false;
        self.empty += 1;
        if self.update && self.empty < 4 {
            return MORE;
        }
        self.empty = 0;
        if let Some(s) = stats {
            s.yield_count = s.yield_count.wrapping_add(1);
        }
        if self.update { PAUSE } else { VM }
    }
}
