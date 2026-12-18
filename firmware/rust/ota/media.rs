//! V1 journal protocol shared by the storage worker and recovery boot.
//! Do not publish a slot before sync, close and an independent readback.
#![forbid(unsafe_code)]
use super::{
    media_adapter::File,
    record::{Record, coffee_ota_record_valid, select},
};
use core::ffi::CStr;

#[cfg(any(feature = "sd-host", feature = "update-host", target_arch = "xtensa"))]
pub(super) const FIRST: &CStr = c"/sd/coffee-ota/journal.0";
#[cfg(any(feature = "sd-host", feature = "update-host", target_arch = "xtensa"))]
pub(super) const SECOND: &CStr = c"/sd/coffee-ota/journal.1";

#[repr(u32)]
#[derive(Clone, Copy, PartialEq, Eq)]
enum Status {
    Ok,
    Missing,
    Open,
    Read,
    Short,
    Trailing,
    Close,
    Invalid,
}
#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Read {
    status: Status,
    error: i32,
    bytes: u32,
}
#[cfg(not(target_arch = "xtensa"))]
impl Read {
    pub(super) fn valid(&self) -> bool {
        self.status == Status::Ok
    }
}
#[repr(u32)]
#[derive(Clone, Copy)]
enum Selection {
    Empty,
    Neither,
    First,
    Second,
    Conflict,
}
#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Diagnostic {
    slots: [Read; 2],
    selected: Selection,
    slot: u8,
}
impl Diagnostic {
    pub(super) const EMPTY: Self = Self {
        slots: [Read {
            status: Status::Ok,
            error: 0,
            bytes: 0,
        }; 2],
        selected: Selection::Empty,
        slot: 0,
    };
}

#[inline(never)]
pub(super) fn read(path: &CStr, record: &mut Record) -> Read {
    let mut file = match File::open(path, false) {
        Ok(file) => file,
        Err((error, missing)) => {
            return Read {
                status: if missing {
                    Status::Missing
                } else {
                    Status::Open
                },
                error,
                bytes: 0,
            };
        }
    };
    let (mut bytes, err) = file.read(record);
    let (status, error) = if bytes != size_of::<Record>() as u32 {
        if let Some(e) = err {
            (Status::Read, e)
        } else {
            (Status::Short, 0)
        }
    } else {
        match file.trailing() {
            Ok(true) => {
                bytes += 1;
                (Status::Trailing, 0)
            }
            Ok(false) => (Status::Ok, 0),
            Err(e) => (Status::Read, e),
        }
    };
    let close = file.close();
    if status != Status::Ok {
        return Read {
            status,
            error,
            bytes,
        };
    }
    if let Err(error) = close {
        return Read {
            status: Status::Close,
            error,
            bytes,
        };
    }
    Read {
        status: if coffee_ota_record_valid(Some(record)) {
            Status::Ok
        } else {
            Status::Invalid
        },
        error: 0,
        bytes,
    }
}

#[inline(never)]
pub(super) fn load(
    first: &CStr,
    second: &CStr,
    records: &mut [Record; 2],
    out: &mut Diagnostic,
) -> Active {
    let [a, b] = records;
    out.slots[0] = read(first, a);
    out.slots[1] = read(second, b);
    out.slot = 0;
    let a = (out.slots[0].status == Status::Ok).then_some(&*a);
    let b = (out.slots[1].status == Status::Ok).then_some(&*b);
    if a.is_none() && b.is_none() {
        out.selected = Selection::Neither;
        return Active::Absent;
    }
    let Some(slot) = select(a, b) else {
        out.selected = Selection::Conflict;
        return Active::Absent;
    };
    out.slot = slot;
    out.selected = if slot == 0 {
        Selection::First
    } else {
        Selection::Second
    };
    if slot == 0 {
        Active::First
    } else {
        Active::Second
    }
}

// A failed commit leaves the same inactive destination available for retry.
// With no journal, the installed protocol starts by writing journal.1.
#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub(super) enum Active {
    Absent,
    First,
    Second,
}
#[cfg(any(feature = "sd-host", feature = "update-host", target_arch = "xtensa"))]
impl Active {
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn staging(self) -> usize {
        usize::from(self != Self::Second)
    }
    #[inline(never)]
    pub(super) fn commit(&mut self, record: &Record, check: &mut Record) -> Result<(), (u8, i32)> {
        let (next, slot, path) = match self {
            Self::Second => (Self::First, 0, FIRST),
            Self::First | Self::Absent => (Self::Second, 1, SECOND),
        };
        write(path, record, check).map_err(|error| (slot, error))?;
        *self = next;
        Ok(())
    }
}
#[inline(always)]
pub(super) fn write(path: &CStr, record: &Record, check: &mut Record) -> Result<(), i32> {
    // Only errors passed to the ESP log cross the platform boundary.
    const EINVAL: i32 = 22;
    const EIO: i32 = 5;
    if !coffee_ota_record_valid(Some(record)) {
        return Err(EINVAL);
    }
    let mut file = File::open(path, true).map_err(|(e, _)| e)?;
    let result = file
        .write(record)
        .and_then(|_| file.flush())
        .and_then(|_| file.sync());
    // A close failure takes precedence over an earlier write error.
    file.close().map_err(|e| if e == 0 { EIO } else { e })?;
    result?;
    if read(path, check).status != Status::Ok || check.bytes() != record.bytes() {
        return Err(EIO);
    }
    Ok(())
}

pub(super) struct Text<'a> {
    pub(super) out: &'a mut [u8],
    pub(super) length: usize,
}
impl Text<'_> {
    pub(super) fn append(&mut self, bytes: &[u8]) {
        for byte in bytes {
            if let Some(dst) = self.out.get_mut(self.length) {
                *dst = *byte;
            }
            self.length += 1;
        }
    }
    pub(super) fn number(&mut self, mut n: u32) {
        let mut digits = [b'0'; 10];
        for byte in digits.iter_mut().rev() {
            *byte += (n % 10) as u8;
            n /= 10;
        }
        let mut significant = false;
        for byte in &digits[..9] {
            significant |= *byte != b'0';
            if significant {
                self.append(&[*byte]);
            }
        }
        self.append(&digits[9..]);
    }
    fn slot(&mut self, r: &Read) {
        self.append(match r.status {
            Status::Ok => b"ok",
            Status::Missing => b"missing",
            Status::Open => b"open",
            Status::Read => b"read",
            Status::Short => b"short",
            Status::Trailing => b"trailing",
            Status::Close => b"close",
            Status::Invalid => b"record",
        });
        self.append(b"/");
        if r.error < 0 {
            self.append(b"-");
        }
        self.number(r.error.unsigned_abs());
        self.append(b"/");
        self.number(r.bytes);
    }
}
impl Diagnostic {
    #[inline(never)]
    pub(super) fn describe(&self, [stack, heap, largest]: [u32; 3], out: &mut [u8]) -> usize {
        let Some((end, room)) = out.split_last_mut() else {
            return 0;
        };
        *end = 0;
        let mut text = Text {
            out: room,
            length: 0,
        };
        text.append(b"journal s0=");
        text.slot(&self.slots[0]);
        text.append(b" s1=");
        text.slot(&self.slots[1]);
        text.append(b" sel=");
        text.append(match self.selected {
            Selection::Empty => b"not-run",
            Selection::Neither => b"no-valid",
            Selection::First => b"slot0",
            Selection::Second => b"slot1",
            Selection::Conflict => b"conflict",
        });
        text.append(b" stack_min=");
        text.number(stack);
        text.append(b" heap=");
        text.number(heap);
        text.append(b"/");
        text.number(largest);
        if let Some(dst) = text.out.get_mut(text.length) {
            *dst = 0;
        }
        text.length
    }
}
