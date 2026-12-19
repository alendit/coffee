//! Per-run counters. Byte totals wrap like the wire counters. Histogram
//! samples and loss totals saturate so a very long run cannot hide loss.
#![forbid(unsafe_code)]
use super::worker_adapter::Metrics;
use crate::snapshots::{Latency, UartTraffic};

impl Latency {
    fn increment(count: &mut u32, saturated: &mut u8) {
        if *count == u32::MAX {
            *saturated = 1;
        } else {
            *count += 1;
        }
    }

    pub(super) fn record(&mut self, start: u64, end: u64, complete: bool) {
        if start == 0 {
            return;
        }
        if !complete || end < start {
            Self::increment(&mut self.incomplete, &mut self.saturated);
            return;
        }
        let duration = u32::try_from(end - start).unwrap_or_else(|_| {
            self.saturated = 1;
            u32::MAX
        });
        let bin = match duration {
            ..=100 => 0,
            101..=250 => 1,
            251..=500 => 2,
            501..=1000 => 3,
            1001..=2500 => 4,
            _ => 5,
        };
        Self::increment(&mut self.buckets[bin], &mut self.saturated);
        self.max_us = self.max_us.max(duration);
    }
}

include!(concat!(env!("OUT_DIR"), "/uart_health.rs"));

impl UartTraffic {
    pub(super) fn reset(&mut self) {
        *self = Self::EMPTY;
        self.worker_stack_min_free_bytes = u32::MAX;
    }

    pub(super) fn snapshot(&self, out: &mut core::mem::MaybeUninit<Self>) {
        let copy = out.write(*self);
        if copy.worker_stack_min_free_bytes == u32::MAX {
            copy.worker_stack_min_free_bytes = 0;
        }
    }

    pub(super) fn first_fault(&mut self) {
        self.worker_errors = self.worker_errors.wrapping_add(1);
    }

    pub(super) fn observe(&mut self, kind: u8, port: usize, value: u32) {
        let counter = match kind {
            STACK => {
                // Only the minimum across both workers is exposed.
                self.worker_stack_min_free_bytes = self.worker_stack_min_free_bytes.min(value);
                return;
            }
            DISCARD => {
                if let Some(discarded) = self.rx_buffer_discarded.get_mut(port) {
                    *discarded = discarded.saturating_add(value);
                }
                return;
            }
            READ => &mut self.read_errors,
            OVERRUN => &mut self.rx_overruns,
            FRAME => &mut self.framing_errors,
            PARITY => &mut self.parity_errors,
            _ => return,
        };
        *counter = counter.wrapping_add(1);
    }

    pub(super) fn accepted(&mut self, port: usize, count: u32) {
        if let Some(sent) = self.tx_fifo_bytes.get_mut(port) {
            *sent = sent.wrapping_add(count);
        }
    }

    pub(super) fn dropped(&mut self, port: usize, length: u32) {
        if let Some(received) = self.rx_bytes.get_mut(port) {
            *received = received.wrapping_add(length);
        }
    }

    pub(super) fn finish(&mut self, port: usize, tx: &Metrics, generated: bool, timeout: bool) {
        let Some(histogram) = self.rx_to_tx_fifo.get_mut(port) else {
            return;
        };
        if timeout {
            self.target_write_lock_timeouts = self.target_write_lock_timeouts.wrapping_add(1);
        }
        if generated {
            self.generated_command_count = self.generated_command_count.wrapping_add(1);
            let requested = &mut self.generated_bytes_requested[port];
            *requested = requested.wrapping_add(tx.length as u32);
            let accepted = &mut self.generated_bytes_enqueued[port];
            *accepted = accepted.wrapping_add(tx.count as u32);
        } else {
            let received = &mut self.rx_bytes[port];
            *received = received.wrapping_add(tx.length as u32);
        }
        histogram.record(tx.rx_us, tx.end_us, tx.complete);
    }
}
