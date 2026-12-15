//! Two-port UART transport. Field layout and result codes follow transport_core.h.
use core::mem::MaybeUninit;

mod capture;

#[repr(C)]
pub struct UartConfig {
    id: u8,
    rx: i32,
    tx: i32,
    baudrate: i32,
    bits: i32,
    parity: i32,
    stop: i32,
    invert_rx: bool,
    invert_tx: bool,
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_owner_claim_mask(
    current: u32,
    occupied: u32,
    requested: u32,
    allowed: u32,
    new_mask: Option<&mut MaybeUninit<u32>>,
) -> bool {
    let Some(mask) = new_mask else {
        return false;
    };
    if requested == 0 || requested != allowed || (current | occupied) & requested != 0 {
        return false;
    }
    mask.write(current | requested);
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_validate_uart_pair(
    ports: Option<&[UartConfig; 2]>,
    allowed: u64,
    minimum: u32,
    maximum: u32,
) -> bool {
    let Some(ports) = ports else {
        return false;
    };
    if minimum == 0 || minimum > maximum {
        return false;
    }
    let mut available = allowed;
    for (index, port) in ports.iter().enumerate() {
        if port.id as usize != index
            || !(minimum as i32..=maximum as i32).contains(&port.baudrate)
            || !(5..=8).contains(&port.bits)
            || !(-1..=1).contains(&port.parity)
            || !(1..=2).contains(&port.stop)
        {
            return false;
        }
        for pin in [port.rx, port.tx] {
            let Some(bit) = 1_u64.checked_shl(pin as u32) else {
                return false;
            };
            if available & bit == 0 {
                return false;
            }
            available &= !bit;
        }
    }
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_validate_egress_bytes(
    direction: u32,
    bytes: *const u8,
    len: usize,
) -> bool {
    direction < 2 && !bytes.is_null() && (1..=64).contains(&len)
}

#[repr(C)]
pub struct Admission {
    total: u8,
    pending: [u8; 2],
    submitters: [u8; 2],
}

impl Admission {
    fn release(&mut self, port: usize) {
        if let Some(pending) = self.pending.get_mut(port) {
            if self.total != 0 && *pending != 0 {
                self.total -= 1;
                *pending -= 1;
            }
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_generated_admission_reserve(
    admission: Option<&mut Admission>,
    direction: u32,
    limit: u8,
) -> bool {
    let Some(a) = admission else {
        return false;
    };
    let d = direction as usize;
    if d >= 2
        || a.total >= limit
        || a.pending[d] >= limit
        || a.submitters[d] == u8::MAX
        || a.pending[0].checked_add(a.pending[1]) != Some(a.total)
    {
        return false;
    }
    a.total += 1;
    a.pending[d] += 1;
    a.submitters[d] += 1;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_generated_admission_submission_complete(
    admission: Option<&mut Admission>,
    direction: u32,
    success: bool,
) {
    if let Some(a) = admission {
        let d = direction as usize;
        if let Some(n) = a.submitters.get_mut(d) {
            *n = n.saturating_sub(1);
        }
        if !success {
            a.release(d);
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_generated_admission_dequeued(
    admission: Option<&mut Admission>,
    direction: u32,
) {
    if let Some(a) = admission {
        a.release(direction as usize);
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_profile_revision_matches(
    actual: *const u8,
    expected: *const u8,
) -> bool {
    if actual.is_null() || expected.is_null() {
        return false;
    }
    // Both strings are NUL-terminated. Stop on either terminator and inspect
    // at most the 64 hexadecimal digits and their required trailing NUL.
    for i in 0..64 {
        let a = unsafe { *actual.add(i) };
        if !a.is_ascii_hexdigit() || a != unsafe { *expected.add(i) } {
            return false;
        }
    }
    unsafe { *actual.add(64) == 0 && *expected.add(64) == 0 }
}

type Context = *mut core::ffi::c_void;

// Keep each synchronous C callback at a named, typed boundary. The stack
// verifier can identify the function pointer in the first ABI register.
macro_rules! callback {
    ($name:ident, $ty:ident, ($($arg:ident: $arg_type:ty),*) -> $ret:ty) => {
        type $ty = extern "C" fn(Context, $($arg_type),*) -> $ret;
        #[inline(never)]
        extern "C" fn $name(f: $ty, ctx: Context, $($arg: $arg_type),*) -> $ret {
            f(ctx, $($arg),*)
        }
    };
}

callback!(notify, Notify, () -> ());
callback!(check, Check, () -> bool);

mod forward;
mod lifecycle;

// Shared transport_core.h strides on both host and Xtensa.
const _: () = {
    assert!(size_of::<capture::Record>() == 304);
    assert!(size_of::<capture::CaptureRing>() == 9736);
    assert!(size_of::<capture::Event>() == 232);
    assert!(size_of::<capture::Batch>() == 3728);
    assert!(size_of::<capture::EventRing>() == 7440);
    assert!(size_of::<lifecycle::Lifecycle>() == 20);
    assert!(size_of::<UartConfig>() == 32);
};
