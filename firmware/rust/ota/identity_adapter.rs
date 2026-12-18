//! The C image readers supply one borrowed chunk at a time.
use super::identity::Scanner;
use core::mem::MaybeUninit;

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_release_scanner_init(dest: Option<&mut MaybeUninit<Scanner>>) {
    if let Some(dest) = dest {
        dest.write(Scanner::EMPTY);
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_ota_release_scanner_update(
    scanner: Option<&mut Scanner>,
    bytes: *const u8,
    count: usize,
) -> bool {
    let Some(scanner) = scanner else {
        return false;
    };
    if count == 0 {
        return true;
    }
    if bytes.is_null() || count > isize::MAX as usize {
        return false;
    }
    // The adapter provides one readable chunk for the duration of this call.
    scanner.feed(unsafe { core::slice::from_raw_parts(bytes, count) });
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_release_scanner_finish(
    scanner: Option<&Scanner>,
    out: Option<&mut MaybeUninit<super::record::Id>>,
) -> bool {
    let (Some(scanner), Some(out)) = (scanner, out) else {
        return false;
    };
    scanner.copy_id(out)
}
