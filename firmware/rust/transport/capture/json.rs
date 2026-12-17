//! Schema 3 wire format. Write into the caller's storage and reserve the NUL
//! byte. A failed write aborts the record and returns zero to the logger.
use super::Record;
use core::mem::MaybeUninit;

struct Line<'a>(&'a mut [MaybeUninit<u8>]);

impl Line<'_> {
    #[inline(never)]
    fn append(&mut self, data: &[u8]) -> Option<()> {
        let (prefix, rest) = core::mem::take(&mut self.0).split_at_mut_checked(data.len())?;
        // The FFI contract requires output separate from all inputs.
        unsafe {
            prefix
                .as_mut_ptr()
                .cast::<u8>()
                .copy_from_nonoverlapping(data.as_ptr(), data.len())
        };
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

    // Metadata consists of NUL-terminated, already validated identifiers.
    // Read no more than fits in the remaining line even on malformed input.
    unsafe fn identifier(&mut self, mut p: *const u8) -> Option<()> {
        while let Some(&b) = unsafe { p.as_ref() } {
            if b == 0 {
                return Some(());
            }
            self.byte(b)?;
            p = unsafe { p.add(1) };
        }
        None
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

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_capture_record_jsonl(
    record: Option<&Record>,
    runtime: *const u8,
    profile: *const u8,
    firmware: *const u8,
    transport: *const u8,
    line: *mut MaybeUninit<u8>,
    capacity: usize,
) -> usize {
    let Some(r) = record else {
        return 0;
    };
    if line.is_null()
        || capacity == 0
        || capacity > isize::MAX as usize
        || !(1..=64).contains(&r.length)
        || r.output_length > 64
        || r.direction > 1
        || r.origin > 2
    {
        return 0;
    }
    let mut out = Line(unsafe { core::slice::from_raw_parts_mut(line, capacity) });
    let mut write = || {
        out.header(r)?;
        out.append(br#","runtime_id":""#)?;
        unsafe { out.identifier(runtime)? };
        out.append(br#"","profile_revision":""#)?;
        unsafe { out.identifier(profile)? };
        out.append(br#"","firmware_revision":""#)?;
        unsafe { out.identifier(firmware)? };
        out.append(br#"","transport_revision":""#)?;
        unsafe { out.identifier(transport)? };
        out.finish(r)
    };
    if write().is_some() {
        capacity - out.0.len() - 1
    } else {
        0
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
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_debug_json(
    page: &crate::snapshots::DebugPage,
    id: &[u8; 33],
    offset: u32,
    dest: *mut MaybeUninit<u8>,
    capacity: usize,
) -> usize {
    if dest.is_null() || capacity > isize::MAX as usize {
        return 0;
    }
    // The query owner reserves an exclusive output region separate from its inputs.
    page.json(id, offset, unsafe {
        core::slice::from_raw_parts_mut(dest, capacity)
    })
    .unwrap_or_default()
}

#[unsafe(no_mangle)]
extern "C" fn coffee_capture_stamp(
    out: &mut MaybeUninit<[u8; 32]>,
    year: u32,
    date: u32,
    time: u32,
) -> bool {
    if !(2024..=9999).contains(&year) || date > 1231 || time > 235960 {
        return false;
    }
    let bytes = out.write([0; 32]);
    bytes[8] = b'T';
    bytes[15] = b'Z';
    for (mut value, target) in [(year * 10000 + date, 0..8), (time, 9..15)] {
        for slot in bytes.iter_mut().take(target.end).skip(target.start).rev() {
            *slot = b'0' + (value % 10) as u8;
            value /= 10;
        }
    }
    true
}

#[cfg(test)]
mod storage_tests {
    use super::*;
    #[test]
    fn debug_records_respect_capacity_and_the_utc_log_catalog() {
        let mut stamp = MaybeUninit::uninit();
        assert!(coffee_capture_stamp(&mut stamp, 2024, 229, 50403));
        assert_eq!(&unsafe { stamp.assume_init() }[..17], b"20240229T050403Z\0");
        assert!(!coffee_capture_stamp(&mut stamp, 2023, 101, 0));
        let mut page = crate::snapshots::DebugPage::EMPTY;
        page.count = 1;
        page.next_offset = 8;
        page.eof = 1;
        page.records[0].sequence = u64::MAX;
        page.records[0].at_us = 987654;
        page.records[0].kind = 2;
        page.records[0].format_version = 1;
        page.records[0].payload_length = 2;
        page.records[0].payload[..2].copy_from_slice(&[0x0f, 0xae]);
        let mut id = [0; 33];
        id[..2].copy_from_slice(b"id");
        let value = br#"{"shot_id":"id","offset":7,"next_offset":8,"eof":true,"records":[{"sequence":18446744073709551615,"at_us":987654,"kind":2,"version":1,"payload_hex":"0fae"}]}"#;
        for cap in 0..=value.len() + 1 {
            let mut out = [0x55_u8; 256];
            let size = unsafe { coffee_debug_json(&page, &id, 7, out.as_mut_ptr().cast(), cap) };
            assert!(out[cap..].iter().all(|&b| b == 0x55));
            if cap <= value.len() {
                assert_eq!(size, 0);
            } else {
                assert_eq!(size, value.len());
                assert_eq!(&out[..size], value);
                assert_eq!(out[size], 0);
            }
        }
    }
}
