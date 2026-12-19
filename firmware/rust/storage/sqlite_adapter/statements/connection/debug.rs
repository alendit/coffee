//! Wire records contain only packed integers, floats and their arrays.
//! The live capture is borrowed from PSRAM. Only the packed row is copied.
#[cfg(not(target_arch = "xtensa"))]
use super::identifier;
use super::{Handle, Store};
#[cfg(not(target_arch = "xtensa"))]
use crate::snapshots::DebugPage;
use crate::snapshots::{CommandWire, DebugRow, DecisionWire, SnapshotWire};
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;

#[cfg(not(target_endian = "little"))]
compile_error!("V1 flow diagnostics use little-endian wire records");

macro_rules! packed_payload {
    ($row:ty) => {
        const _: () =
            assert!(align_of::<$row>() == 1 && size_of::<$row>() <= DebugRow::EMPTY.payload.len());
        impl $row {
            pub(in crate::storage) fn payload(&self) -> &[u8] {
                // SAFETY: repr(C,packed) arrays of initialized scalars
                // have no intervening or trailing padding.
                unsafe {
                    core::slice::from_raw_parts(core::ptr::from_ref(self).cast(), size_of::<Self>())
                }
            }
        }
    };
}
packed_payload!(SnapshotWire);
packed_payload!(DecisionWire);
packed_payload!(CommandWire);

#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
#[inline(never)]
#[unsafe(no_mangle)]
pub(in crate::storage) extern "C" fn coffee_debug_store(owner: Handle) -> bool {
    use crate::pump::state::capture_adapter as capture;
    unsafe extern "C" {
        safe fn coffee_capture_operation();
    }
    let Some(slot) = capture::take() else {
        return false;
    };
    let rc = Store::client(owner).map(|mut db| {
        coffee_capture_operation();
        db.write_debug(slot.record()).err().unwrap_or(0)
    });
    capture::restore(slot, rc)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_flow_debug_write(
    owner: Handle,
    slot: Option<&crate::snapshots::DebugSlot>,
) -> i32 {
    let (Some(mut db), Some(slot)) = (Store::client(owner), slot) else {
        return super::MISUSE;
    };
    db.write_debug(slot).err().unwrap_or(0)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_flow_debug_page(
    owner: Handle,
    id: *const u8,
    offset: u32,
    limit: u16,
    out: Option<&mut MaybeUninit<DebugPage>>,
) -> i32 {
    let (Some(mut db), Some(key), Some(out)) =
        (Store::client(owner), unsafe { identifier(id) }, out)
    else {
        return 25;
    };
    let page = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    db.debug_page(&key, offset, limit, page).err().unwrap_or(0)
}
