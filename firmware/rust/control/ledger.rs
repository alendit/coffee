//! Receipts are borrowed from the caller's locked ledger. Repeated request IDs
//! replay a result only when both operation and fingerprint match.
use super::{MaybeUninit, RequestLedger, RequestReceipt};
use core::ptr::null_mut;

const NEW: i32 = 0;
const DUPLICATE: i32 = 1;
const CONFLICT: i32 = -1;
const TOO_OLD: i32 = -2;
const SESSION: i32 = -3;

impl RequestLedger {
    pub(super) unsafe fn matches(&self, id: *const u8) -> bool {
        if id.is_null() {
            return false;
        }
        for (i, &byte) in self.session_id.iter().enumerate() {
            if unsafe { *id.add(i) } != byte {
                return false;
            }
            if byte == 0 {
                return i != 0;
            }
        }
        false
    }

    pub(super) fn find(&mut self, request_id: u32) -> Option<&mut RequestReceipt> {
        self.receipts
            .iter_mut()
            .find(|r| r.valid && r.request_id == request_id)
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_request_ledger_reset(
    ledger: Option<&mut MaybeUninit<RequestLedger>>,
    session: *const u8,
) -> bool {
    let Some(ledger) = ledger else {
        return false;
    };
    if session.is_null() {
        return false;
    }
    let Some(n) = (0..64).find(|&i| unsafe { *session.add(i) == 0 }) else {
        return false;
    };
    if n == 0 {
        return false;
    }
    // The zero value means an unused receipt and an empty ledger.
    unsafe {
        ledger.as_mut_ptr().write_bytes(0, 1);
        let id = &mut ledger.assume_init_mut().session_id;
        id.as_mut_ptr().copy_from_nonoverlapping(session, n);
    }
    true
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_request_find(
    ledger: Option<&mut RequestLedger>,
    session: *const u8,
    id: u32,
) -> *mut RequestReceipt {
    let Some(ledger) = ledger else {
        return null_mut();
    };
    if id == 0 || !unsafe { ledger.matches(session) } {
        return null_mut();
    }
    ledger.find(id).map_or(null_mut(), core::ptr::from_mut)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_request_begin(
    ledger: Option<&mut RequestLedger>,
    session: *const u8,
    operation: u8,
    id: u32,
    fingerprint: Option<&[u8; 32]>,
    out: Option<&mut MaybeUninit<*mut RequestReceipt>>,
) -> i32 {
    let Some(out) = out else {
        return CONFLICT;
    };
    let out = out.write(null_mut());
    let (Some(ledger), Some(fingerprint)) = (ledger, fingerprint) else {
        return CONFLICT;
    };
    if id == 0 {
        return CONFLICT;
    }
    if !unsafe { ledger.matches(session) } {
        return SESSION;
    }
    if let Some(prior) = ledger.find(id) {
        if prior.operation != operation || prior.fingerprint != *fingerprint {
            return CONFLICT;
        }
        *out = prior;
        return DUPLICATE;
    }
    if id <= ledger.watermark {
        return TOO_OLD;
    }
    let Some(receipt) = ledger.receipts.get_mut(ledger.next as usize) else {
        return CONFLICT;
    };
    // All scalar fields admit zero, including the two boolean flags.
    unsafe { core::ptr::write_bytes(receipt, 0, 1) };
    receipt.valid = true;
    receipt.operation = operation;
    receipt.state = 1;
    receipt.direction = u8::MAX;
    receipt.request_id = id;
    receipt.fingerprint = *fingerprint;
    ledger.next = ledger.next.wrapping_add(1) % 16;
    ledger.watermark = id;
    *out = receipt;
    NEW
}
