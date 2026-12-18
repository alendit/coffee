//! The synchronous USB client. Only one driver operation is outstanding.
//! The wire offset advances on the storage receipt. Both output links
//! must receive each complete event before another block can be read.
#![forbid(unsafe_code)]
use super::{Authority, receive::BLOCK, sender};
use crate::{
    ota::{
        media::Text,
        update_adapter::{Loan, queue::clock},
    },
    snapshots::{ReceiveStats, UpdateRequest, UsbWireIo as Io},
};
use core::mem::MaybeUninit;

include!(concat!(env!("OUT_DIR"), "/wire.rs"));

enum Phase {
    ProbeCdc,
    CheckCdc,
    WriteCdc,
    FlushCdc,
    PollCdc,
    WaitCdc,
    ProbeSerial,
    CheckSerial,
    WriteSerial,
    WaitSerial,
    Read,
}

pub(in crate::ota) struct Session {
    block: Loan,
    lease: u32,
    size: u32,
    stored: u32,
    phase: Phase,
    connected: bool,
    sending_ms: u64,
    started: u64,
    profiled: u64,
    bulk_us: u64,
    ack_us: u64,
}

impl Session {
    // Initialize in the binding's slot. Returning a Session by value kept
    // two extra copies live across queue cancellation on Xtensa.
    pub(in crate::ota) fn open(
        storage: &mut MaybeUninit<Self>,
        req: &mut UpdateRequest,
        io: &mut Io,
    ) -> u8 {
        req.machine_off = 1;
        let Some(block) = sender::begin(req) else {
            if req.poc_lease != 0 {
                sender::abandon(req.poc_lease);
            }
            return START_FAILED;
        };
        let session = storage.write(Self {
            block,
            lease: req.poc_lease,
            size: req.size_bytes,
            stored: 0,
            phase: Phase::ProbeCdc,
            connected: false,
            sending_ms: 0,
            started: 0,
            profiled: 0,
            bulk_us: 0,
            ack_us: 0,
        });
        session.emit(io, req.poc_target_slot, req.expected_generation)
    }

    pub(in crate::ota) fn block(&self) -> &Loan {
        &self.block
    }

    fn fail(&self, reason: u8) -> u8 {
        sender::abandon(self.lease);
        reason
    }

    fn failed_event(&self) -> u8 {
        self.fail(if self.stored == 0 {
            READY_FAILED
        } else {
            ACK_FAILED
        })
    }

    fn emit(&mut self, io: &mut Io, slot: u8, generation: u32) -> u8 {
        let mut event = Text {
            out: &mut io.event,
            length: 0,
        };
        event.append(b"COFFEE_OTA_EVENT:");
        if self.stored == 0 {
            event.append(b"READY:{\"size\":");
            event.number(self.size);
            event.append(b",\"block_bytes\":");
            event.number(BLOCK);
            event.append(b",\"target_slot\":");
            event.number(slot.into());
            event.append(b",\"generation\":");
            event.number(generation);
        } else {
            event.append(b"ACK:{\"received\":");
            event.number(self.stored);
        }
        event.append(b"}\n");
        if event.length >= event.out.len() {
            return self.failed_event();
        }
        io.length = event.length as u32;
        io.offset = 0;
        self.connected = false;
        self.phase = Phase::ProbeCdc;
        CDC_CONNECTED
    }

    fn serial(&mut self, io: &mut Io) -> u8 {
        io.offset = 0;
        self.phase = Phase::ProbeSerial;
        SERIAL_CONNECTED
    }

    fn sent(
        &mut self,
        io: &mut Io,
        stats: &mut MaybeUninit<ReceiveStats>,
        record: &mut MaybeUninit<Authority>,
    ) -> u8 {
        if !self.connected {
            return self.failed_event();
        }
        if self.stored == 0 {
            self.started = clock();
        } else {
            self.ack_us = self
                .ack_us
                .wrapping_add(clock().wrapping_sub(self.profiled));
        }
        if self.stored == self.size {
            io.elapsed_us = clock().wrapping_sub(self.started);
            if !sender::close(self.lease, false, Some(stats), Some(record)) {
                return self.fail(FINISH_FAILED);
            }
            return OK;
        }
        io.offset = 0;
        io.length = BLOCK.min(self.size - self.stored);
        io.timeout_ms = 10_000;
        self.profiled = clock();
        self.phase = Phase::Read;
        READ
    }

    pub(in crate::ota) fn next(
        &mut self,
        io: &mut Io,
        value: u32,
        stats: &mut MaybeUninit<ReceiveStats>,
        record: &mut MaybeUninit<Authority>,
    ) -> u8 {
        use Phase::*;
        match self.phase {
            ProbeCdc => {
                if value == 0 {
                    return self.serial(io);
                }
                self.sending_ms = clock() / 1000;
                self.phase = CheckCdc;
                CDC_CONNECTED
            }
            ProbeSerial => {
                if value == 0 {
                    return self.sent(io, stats, record);
                }
                self.sending_ms = clock() / 1000;
                self.phase = CheckSerial;
                SERIAL_CONNECTED
            }
            CheckCdc | CheckSerial => {
                if value == 0 {
                    return self.failed_event();
                }
                self.connected = true;
                if matches!(self.phase, CheckCdc) {
                    self.phase = WriteCdc;
                    CDC_WRITE
                } else {
                    self.phase = WriteSerial;
                    io.timeout_ms = 10;
                    SERIAL_WRITE
                }
            }
            WriteCdc | WriteSerial => {
                if value > io.length - io.offset {
                    return self.failed_event();
                }
                io.offset += value;
                if matches!(self.phase, WriteCdc) {
                    if value == 0 {
                        self.phase = PollCdc;
                        CDC_POLL
                    } else {
                        self.phase = FlushCdc;
                        CDC_FLUSH
                    }
                } else if value == 0 {
                    self.phase = WaitSerial;
                    PAUSE
                } else if io.offset == io.length {
                    self.sent(io, stats, record)
                } else {
                    SERIAL_WRITE
                }
            }
            FlushCdc => {
                if io.offset == io.length {
                    return self.serial(io);
                }
                self.phase = WriteCdc;
                CDC_WRITE
            }
            PollCdc => {
                self.phase = WaitCdc;
                PAUSE
            }
            WaitCdc | WaitSerial => {
                if (clock() / 1000).wrapping_sub(self.sending_ms) >= 1000 {
                    return self.failed_event();
                }
                if matches!(self.phase, WaitCdc) {
                    self.phase = WriteCdc;
                    CDC_WRITE
                } else {
                    self.phase = WriteSerial;
                    SERIAL_WRITE
                }
            }
            Read => {
                self.bulk_us = self
                    .bulk_us
                    .wrapping_add(clock().wrapping_sub(self.profiled));
                if value != io.length {
                    return self.fail(TIMEOUT);
                }
                if sender::write(self.lease, value) != Some(self.stored + value) {
                    return self.fail(WRITE_FAILED);
                }
                self.stored += value;
                self.profiled = clock();
                self.emit(io, 0, 0)
            }
        }
    }

    pub(in crate::ota) fn profile(&self, io: &Io, stats: &mut ReceiveStats) {
        stats.bulk_read_us = self.bulk_us;
        stats.bulk_read_calls = self.stored.div_ceil(BLOCK);
        stats.bulk_bytes_read = io.reads.bytes_read;
        stats.usb_poll_count = io.reads.poll_count;
        stats.usb_yield_count = io.reads.yield_count;
        stats.ack_emit_us = self.ack_us;
    }
}
