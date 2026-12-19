//! Serialize per target. A lease is checked at the last possible point
//! before writing, with the destination lock held and control unlocked.
#![forbid(unsafe_code)]
use super::*;
use forward::*;

const MIRRORED: u8 = 0;
const GENERATED: u8 = 1;
const CONTROL: u8 = 2;
const WAIT: u8 = 0x08;
const ENQUEUE: u8 = 0x10;

pub(super) enum Source<'a> {
    Received(&'a [u8], u64),
    Command(&'a [u8]),
    Frame(&'a mut control::Event),
}

impl Source<'_> {
    fn bytes(&self) -> Option<&[u8]> {
        match self {
            Self::Received(data, _) | Self::Command(data) => Some(*data),
            Self::Frame(e) => e.output.get(..usize::from(e.output_length)),
        }
        .filter(|data| (1..=64).contains(&data.len()))
    }
}

impl Endpoint {
    pub(super) fn raw(&self, bytes: &[u8], time: u64) -> (u32, usize) {
        let (code, count, _) = self.transmit(Source::Received(bytes, time));
        (code, count)
    }
    pub(super) fn frame(&self, event: &mut control::Event) -> (u32, usize) {
        let (code, count, _) = self.transmit(Source::Frame(event));
        (code, count)
    }

    #[inline(never)]
    pub(super) fn withdraw_steam(&self, generation: u32) {
        self.borrow(true, |core, _| {
            if core.steam_water.generation == generation {
                core.withdraw_water(self.now());
            }
        });
    }

    #[inline(never)]
    fn admit(&self, source: &mut Source<'_>, tx: &Metrics) -> u32 {
        if tx.origin == GENERATED && self.driver(RUNNING, tx, None) == 0 {
            return CANCELLED;
        }
        match source {
            Source::Command(_) if self.claimed(tx) => return CONTROL_OWNED,
            Source::Frame(event) => {
                let generation = event.steam_water_generation;
                if generation != 0 && self.driver(STEAM, tx, None) == 0 {
                    self.withdraw_steam(generation);
                }
                let Some(authorized) = self.borrow(false, |core, _| {
                    control::authorize(Some(core), Some(event), self.now())
                }) else {
                    return CANCELLED;
                };
                // An expired edit may be replaced by its stock frame.
                // A revoked injection or stale safe-off has no fallback.
                if event.dropped || (!authorized && (event.injection || event.startup_prime_off)) {
                    return CANCELLED;
                }
            }
            _ => {}
        }
        COMPLETE
    }

    #[inline(never)]
    fn enqueue(&self, tx: &mut Metrics, data: &[u8]) -> (u32, usize) {
        let abort_mask = i32::from(if tx.origin == GENERATED {
            FAULTED | STOPPING
        } else {
            FAULTED
        });
        let mut fifo = Metrics::new(tx.target, 0, tx.origin, 0);
        // Detach fences new admissions. Already admitted frames drain
        // normally, except for a transport fault or generated stop.
        write(
            data.len(),
            tx.ticks,
            || self.driver(TX_STATE, tx, None) & abort_mask != 0,
            |offset, _| {
                let Some(rest) = data.get(offset..) else {
                    return -1;
                };
                let n = self.bytes(TX_WRITE, &mut fifo, rest);
                if n > 0 {
                    self.traffic(&fifo, |state| state.accepted(self.port(), n as u32));
                }
                n
            },
            || {
                self.driver(PAUSE, tx, None);
            },
        )
    }

    #[inline(never)]
    fn record(&self, tx: &mut Metrics, source: &mut Source<'_>, code: u32) {
        let timeout = code == LOCK_TIMEOUT;
        tx.complete = code == COMPLETE && tx.count == tx.length;
        tx.enqueued = !timeout;
        tx.flags = match code {
            COMPLETE => 0,
            STALLED | LOCK_TIMEOUT => 3,
            CANCELLED => 4,
            _ => 2,
        };
        if timeout {
            if let Source::Frame(e) = source {
                tx.length = usize::from(e.length);
                e.timing_flags |= WAIT;
            }
        } else {
            tx.end_us = self.now();
        }
        let generated = tx.origin == GENERATED && !(timeout && matches!(source, Source::Frame(_)));
        self.traffic(tx, |state| {
            state.finish(self.port(), tx, generated, timeout)
        });
        if timeout {
            tx.end_us = self.now();
        }
        match source {
            Source::Frame(e) => {
                if tx.measured {
                    e.tx_lock_wait_us = tx.wait_us;
                    e.timing_flags |= WAIT;
                }
                if !timeout {
                    e.tx_fifo_enqueued_us = tx.end_us;
                    e.timing_flags |= ENQUEUE;
                }
                self.driver(TX_CONTROL, tx, Some(e));
            }
            Source::Command(data) | Source::Received(data, _) => {
                self.bytes(TX_RAW, tx, data);
            }
        }
    }

    #[inline(never)]
    pub(super) fn transmit(&self, mut source: Source<'_>) -> (u32, usize, u64) {
        let (origin, rx_us) = match &source {
            Source::Received(_, rx) => (MIRRORED, *rx),
            Source::Command(_) => (GENERATED, 0),
            Source::Frame(e) if usize::from(e.direction) == self.port() => {
                (if e.injection { GENERATED } else { CONTROL }, e.rx_us)
            }
            _ => return (INVALID, 0, 0),
        };
        let Some(data) = source.bytes() else {
            return (INVALID, 0, 0);
        };
        let mut tx = Metrics::new(1 - self.port() as u32, rx_us, origin, data.len());
        let baud = self.driver(TX_BAUD, &tx, None);
        if baud <= 0 {
            return (IO_ERROR, 0, 0);
        }
        // Ten wire bits per byte plus a quarter second, capped at 2.5 s.
        tx.ticks = ((tx.length as u32 * 10000).div_ceil(baud as u32) + 250).min(2500);
        tx.ticks = self.driver(TX_TICKS, &tx, None).max(1) as u32;
        let result = serialized(
            &mut tx,
            |tx| {
                let start = self.now();
                let lock = self.driver(TX_LOCK, tx, None);
                if lock >= 0 {
                    tx.measured = true;
                    tx.wait_us = self.now().wrapping_sub(start);
                }
                lock > 0
            },
            |tx| {
                let mut code = self.admit(&mut source, tx);
                if code == COMPLETE {
                    // Re-read both bytes and length only after final authorization.
                    if let Some(data) = source.bytes() {
                        tx.length = data.len();
                        (code, tx.count) = self.enqueue(tx, data);
                        self.record(tx, &mut source, code);
                    } else {
                        code = CANCELLED;
                    }
                }
                code
            },
            |tx| {
                self.driver(TX_UNLOCK, tx, None);
            },
        );
        let Some(code) = result else {
            self.record(&mut tx, &mut source, LOCK_TIMEOUT);
            return (LOCK_TIMEOUT, 0, tx.end_us);
        };
        if !tx.enqueued && tx.rx_us != 0 {
            self.traffic(&tx, |state| {
                if let Some(histogram) = state.rx_to_tx_fifo.get_mut(self.port()) {
                    histogram.record(tx.rx_us, 0, false);
                }
            });
        }
        (code, tx.count, tx.end_us)
    }
}
