//! Schema 3 wire format. Write into the caller's storage and reserve the NUL
//! byte. A failed write aborts the record and returns zero to the logger.
#![forbid(unsafe_code)]
use super::Record;
use core::mem::MaybeUninit;

struct Line<'a>(&'a mut [MaybeUninit<u8>]);

impl Line<'_> {
    #[inline(never)]
    fn append(&mut self, data: &[u8]) -> Option<()> {
        let (prefix, rest) = core::mem::take(&mut self.0).split_at_mut_checked(data.len())?;
        for (out, &byte) in prefix.iter_mut().zip(data) {
            out.write(byte);
        }
        self.0 = rest;
        Some(())
    }

    fn byte(&mut self, value: u8) -> Option<()> {
        let (first, rest) = core::mem::take(&mut self.0).split_first_mut()?;
        first.write(value);
        self.0 = rest;
        Some(())
    }

    #[inline(never)]
    fn number(&mut self, mut value: u64) -> Option<()> {
        let mut digits = [0; 20];
        let mut start = digits.len();
        while let Some(index) = start.checked_sub(1) {
            start = index;
            let q = value / 10;
            *digits.get_mut(index)? = b'0' + (value - q * 10) as u8;
            if q == 0 {
                break;
            }
            value = q;
        }
        self.append(digits.get(start..)?)
    }

    fn timing(&mut self, flag: u8, value: u64) -> Option<()> {
        if flag == 0 {
            self.append(b"null")
        } else {
            self.number(value)
        }
    }

    #[inline(never)]
    fn hex(&mut self, data: &[u8]) -> Option<()> {
        const HEX: &[u8; 16] = b"0123456789abcdef";
        for &b in data {
            self.byte(HEX[(b >> 4) as usize])?;
            self.byte(HEX[(b & 15) as usize])?;
        }
        Some(())
    }

    fn session(&mut self, r: &Record) -> Option<()> {
        self.append(br#","session_id":""#)?;
        let end = r.control_session_id.iter().position(|&b| b == 0)?;
        self.append(r.control_session_id.get(..end)?)
    }

    fn generation(&mut self, r: &Record) -> Option<()> {
        self.append(br#","generation":"#)?;
        self.number(r.control_generation.into())
    }

    fn header(&mut self, r: &Record) -> Option<()> {
        self.append(br#"{"elapsed_us":"#)?;
        self.number(if r.rx_read_us == 0 {
            r.tx_fifo_enqueued_us
        } else {
            r.rx_read_us
        })?;
        self.append(if r.direction == 0 {
            br#","source":"lcc","hex":""#
        } else {
            br#","source":"gicar","hex":""#
        })?;
        self.hex(r.bytes.get(..r.length as usize)?)?;
        self.append(br#"","clock":"esp_timer_since_boot_us","sequence":"#)?;
        self.number(r.sequence.into())?;
        self.append(if r.direction == 0 {
            br#","direction":"lcc_to_gicar""#
        } else {
            br#","direction":"gicar_to_lcc""#
        })?;
        self.append(if r.origin == 1 {
            br#","origin":"generated""#
        } else {
            br#","origin":"mirrored""#
        })?;
        self.append(br#","flags":"#)?;
        self.number(r.flags.into())?;
        self.append(br#","length":"#)?;
        self.number(r.length.into())?;
        self.append(br#","tx_fifo_enqueued":"#)?;
        self.number(r.tx_fifo_enqueued.into())?;
        self.append(if matches!(r.record_type, 1 | 2) {
            br#","timing_scope":"frame""#
        } else {
            br#","timing_scope":"chunk""#
        })?;
        let flags = r.timing_flags;
        self.append(br#","timing_valid":"#)?;
        self.number(flags.into())?;
        self.append(br#","rx_read_us":"#)?;
        self.timing(flags & 1, r.rx_read_us)?;
        self.append(br#","tx_fifo_enqueued_us":"#)?;
        self.timing(flags & 16, r.tx_fifo_enqueued_us)?;
        self.append(br#","frame_ready_us":"#)?;
        self.timing(flags & 2, r.frame_ready_us)?;
        self.append(br#","rule_processed_us":"#)?;
        self.timing(flags & 4, r.rule_processed_us)?;
        self.append(br#","tx_lock_wait_us":"#)?;
        self.timing(flags & 8, r.tx_lock_wait_us)
    }

    fn control(&mut self, r: &Record) -> Option<()> {
        self.append(br#","record_type":"control_frame","frame_id":"#)?;
        self.number(r.frame_id.into())?;
        self.session(r)?;
        self.append(b"\"")?;
        self.generation(r)?;
        self.append(br#","rule_id":"#)?;
        self.number(r.control_rule_id.into())?;
        self.append(br#","action":""#)?;
        self.append(match r.control_action {
            1 => b"patch",
            2 => b"replace",
            3 => b"drop",
            _ => b"pass",
        })?;
        self.append(br#"","owner_ids":["#)?;
        for (i, &id) in r
            .control_owner_ids
            .iter()
            .take(r.control_owner_count as usize)
            .enumerate()
        {
            if i != 0 {
                self.byte(b',')?;
            }
            self.number(id.into())?;
        }
        self.append(br#"],"ingress":{"hex":""#)?;
        self.hex(r.bytes.get(..r.length as usize)?)?;
        self.append(br#"","rx_us":"#)?;
        self.number(r.rx_read_us)?;
        self.append(br#"},"egress":{"dropped":"#)?;
        if r.control_action == 3 {
            self.append(br#"true,"hex":null,"length":0"#)
        } else {
            self.append(b"false,")?;
            self.output(r)
        }
    }

    fn injection(&mut self, r: &Record) -> Option<()> {
        self.append(br#","record_type":"control_injection","request_id":"#)?;
        self.number(r.control_request_id.into())?;
        self.session(r)?;
        self.append(br#"","boundary_frame_id":"#)?;
        self.number(r.frame_id.into())?;
        self.generation(r)?;
        self.append(br#","egress":{"#)?;
        self.output(r)
    }

    fn output(&mut self, r: &Record) -> Option<()> {
        self.append(br#""hex":""#)?;
        self.hex(r.output_bytes.get(..r.output_length as usize)?)?;
        self.append(br#"","length":"#)?;
        self.number(r.output_length.into())
    }

    fn finish(&mut self, r: &Record) -> Option<()> {
        self.append(br#"","capture_schema_revision":3"#)?;
        if r.origin == 2 || r.record_type == 2 {
            if r.origin == 2 {
                self.control(r)?;
            } else {
                self.injection(r)?;
            }
            self.append(br#","tx_fifo_enqueued":"#)?;
            self.number(r.tx_fifo_enqueued.into())?;
            self.append(br#","tx_fifo_enqueued_us":"#)?;
            self.number(r.tx_fifo_enqueued_us)?;
            self.append(br#","flags":"#)?;
            self.number(r.flags.into())?;
            self.byte(b'}')?;
        }
        self.append(b"}\n\0")
    }
}

impl Record {
    // All four identifiers are detached from the live session before
    // entering the encoder. Reserve one byte for the trailing NUL.
    #[inline(never)]
    pub(crate) fn jsonl(
        &self,
        [runtime, profile, firmware, transport]: [&[u8]; 4],
        line: &mut [MaybeUninit<u8>],
    ) -> Option<usize> {
        if !(1..=64).contains(&self.length)
            || self.output_length > 64
            || self.direction > 1
            || self.origin > 2
        {
            return None;
        }
        let capacity = line.len();
        let mut out = Line(line);
        out.header(self)?;
        out.append(br#","runtime_id":""#)?;
        out.append(runtime)?;
        out.append(br#"","profile_revision":""#)?;
        out.append(profile)?;
        out.append(br#"","firmware_revision":""#)?;
        out.append(firmware)?;
        out.append(br#"","transport_revision":""#)?;
        out.append(transport)?;
        out.finish(self)?;
        Some(capacity - out.0.len() - 1)
    }
}

// Storage queries use validated fixed-size shot identifiers. There is no
// allocation and partial records never acquire a successful page receipt.
impl Line<'_> {
    fn debug_page(
        &mut self,
        page: &crate::snapshots::DebugPage,
        id: &[u8; 33],
        offset: u32,
    ) -> Option<()> {
        if page.count > 4 {
            return None;
        }
        let end = id.iter().position(|&b| b == 0)?;
        self.append(br#"{"shot_id":""#)?;
        self.append(id.get(..end)?)?;
        self.append(br#"","offset":"#)?;
        self.number(offset.into())?;
        self.append(br#","next_offset":"#)?;
        self.number(page.next_offset.into())?;
        self.append(br#","eof":"#)?;
        self.append(if page.eof != 0 { b"true" } else { b"false" })?;
        self.append(br#","records":["#)?;
        for (i, record) in page
            .records
            .iter()
            .take(usize::from(page.count))
            .enumerate()
        {
            if record.payload_length == 0 {
                return None;
            }
            if i != 0 {
                self.byte(b',')?;
            }
            self.append(br#"{"sequence":"#)?;
            self.number(record.sequence)?;
            self.append(br#","at_us":"#)?;
            self.number(record.at_us)?;
            self.append(br#","kind":"#)?;
            self.number(record.kind.into())?;
            self.append(br#","version":"#)?;
            self.number(record.format_version.into())?;
            self.append(br#","payload_hex":""#)?;
            self.hex(record.payload.get(..usize::from(record.payload_length))?)?;
            self.append(br#""}"#)?;
        }
        self.append(b"]}\0")
    }
}

impl crate::snapshots::DebugPage {
    #[inline(never)]
    pub(crate) fn json(
        &self,
        id: &[u8; 33],
        offset: u32,
        output: &mut [MaybeUninit<u8>],
    ) -> Option<usize> {
        let capacity = output.len();
        let mut line = Line(output);
        line.debug_page(self, id, offset)?;
        Some(capacity - line.0.len() - 1)
    }
}
