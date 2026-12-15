//! An explicitly requested diagnostic is never replayed on reconnect.
use core::mem::MaybeUninit;

const IDLE: u32 = 0;
const QUEUED: u32 = 1;
const PENDING: u32 = 2;
const COMPLETE: u32 = 3;
const FAILED: u32 = 4;
const UNKNOWN: u32 = 5;

#[repr(C)]
pub struct Probe {
    kind: u32,
    state: u32,
    id: u32,
    generation: u32,
    conn: u16,
    status: i32,
    value: u16,
}
const _: () = assert!(size_of::<Probe>() == 28);

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_diag_probe_init(p: Option<&mut MaybeUninit<Probe>>) {
    if let Some(p) = p {
        unsafe { p.as_mut_ptr().write_bytes(0, 1) }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_diag_probe_admit(
    p: Option<&mut Probe>,
    kind: u32,
    id: u32,
    conn: u16,
    generation: u32,
) -> bool {
    let Some(p) = p else { return false };
    if !matches!(kind, 1 | 2) || id == 0 || !matches!(p.state, IDLE | COMPLETE | FAILED | UNKNOWN) {
        return false;
    }
    *p = Probe {
        kind,
        state: QUEUED,
        id,
        generation,
        conn,
        status: 0,
        value: 0,
    };
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_diag_probe_start(p: Option<&mut Probe>, id: u32) -> bool {
    let Some(p) = p else { return false };
    if p.id != id || p.state != QUEUED {
        return false;
    }
    p.state = PENDING;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_diag_probe_reject(
    p: Option<&mut Probe>,
    id: u32,
    status: i32,
) -> bool {
    let Some(p) = p else { return false };
    if p.id != id || p.state != QUEUED {
        return false;
    }
    p.state = FAILED;
    p.status = status;
    p.value = 0;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_diag_probe_matches(
    p: Option<&Probe>,
    id: u32,
    conn: u16,
    generation: u32,
) -> bool {
    p.is_some_and(|p| {
        p.state == PENDING && p.id == id && p.conn == conn && p.generation == generation
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_diag_probe_finish(
    p: Option<&mut Probe>,
    id: u32,
    conn: u16,
    generation: u32,
    status: i32,
    value: u16,
) -> bool {
    let Some(p) = p else { return false };
    if !coffee_scale_diag_probe_matches(Some(p), id, conn, generation) {
        return false;
    }
    p.state = if status == 0 { COMPLETE } else { FAILED };
    p.status = status;
    p.value = value;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_diag_probe_disconnect(
    p: Option<&mut Probe>,
    conn: u16,
    generation: u32,
    status: i32,
) -> bool {
    let Some(p) = p else { return false };
    if p.state != PENDING || p.conn != conn || p.generation != generation {
        return false;
    }
    p.state = UNKNOWN;
    p.status = status;
    true
}
