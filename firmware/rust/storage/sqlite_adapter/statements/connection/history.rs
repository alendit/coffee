//! Borrow the existing PSRAM result pages. No page is ever built on
//! the task stack. Release all SQLite loans before returning to a client.
use super::{Handle, MISUSE, Store, identifier};
#[cfg(not(target_arch = "xtensa"))]
use crate::{
    snapshots::{PressurePage, ScalePage, ShotPage, ShotReview, StatisticsPage},
    storage::history::Statistics,
};
use crate::{
    snapshots::{SamplePage, ShotRecord, ThermalRecord},
    storage::history::Window,
};
use core::mem::MaybeUninit;
const RANGE: i32 = 25;

// SAFETY: queue pages are generated C records containing only numbers
// and arrays of numbers. Zero is a valid initial value for every field.
unsafe fn init<T>(out: &mut MaybeUninit<T>) -> &mut T {
    unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    }
}

#[cfg(not(target_arch = "xtensa"))]
macro_rules! stream {
    ($name:ident,$ty:ty,$call:ident) => {
        #[unsafe(no_mangle)]
        unsafe extern "C" fn $name(
            owner: Handle,
            id: *const u8,
            offset: u32,
            limit: u16,
            out: Option<&mut MaybeUninit<$ty>>,
        ) -> i32 {
            let (Some(mut db), Some(key), Some(out)) =
                (Store::client(owner), unsafe { identifier(id) }, out)
            else {
                return RANGE;
            };
            db.$call(
                Window {
                    id: &key,
                    offset,
                    limit,
                },
                || unsafe { init(out) },
            )
            .err()
            .unwrap_or(0)
        }
    };
}
#[cfg(not(target_arch = "xtensa"))]
stream!(coffee_shot_store_sample_page, SamplePage, samples);
#[cfg(not(target_arch = "xtensa"))]
stream!(coffee_shot_store_scale_event_page, ScalePage, scale_page);
#[cfg(not(target_arch = "xtensa"))]
stream!(
    coffee_shot_store_pressure_event_page,
    PressurePage,
    pressure_page
);

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_thermal_page(
    owner: Handle,
    id: *const u8,
    first: u32,
    offset: u32,
    limit: u16,
    history: bool,
    rows: *mut MaybeUninit<ThermalRecord>,
    count: Option<&mut MaybeUninit<u16>>,
    eof: Option<&mut MaybeUninit<u8>>,
) -> i32 {
    let (Some(mut db), Some(key), Some(count), Some(eof)) =
        (Store::client(owner), unsafe { identifier(id) }, count, eof)
    else {
        return RANGE;
    };
    if rows.is_null() || limit == 0 || usize::from(limit) > SamplePage::EMPTY.thermal_samples.len()
    {
        return RANGE;
    }
    // The caller supplies exactly the capacity it offers, which can be
    // smaller than a recording page in the post-shot fit.
    let rows = unsafe { core::slice::from_raw_parts_mut(rows, limit.into()) };
    let w = Window {
        id: &key,
        offset,
        limit,
    };
    match db.thermal_page(w, first, history, rows) {
        Ok((n, end)) => {
            count.write(n);
            eof.write(end);
            0
        }
        Err(code) => code,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_shot_detail(
    owner: Handle,
    id: *const u8,
    out: Option<&mut MaybeUninit<ShotRecord>>,
) -> i32 {
    let (Some(mut db), Some(key), Some(out)) =
        (Store::client(owner), unsafe { identifier(id) }, out)
    else {
        return MISUSE;
    };
    db.detail_shot(&key, unsafe { init(out) })
        .err()
        .unwrap_or(0)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_shot_page(
    owner: Handle,
    offset: u32,
    limit: u16,
    out: Option<&mut MaybeUninit<ShotPage>>,
) -> i32 {
    let (Some(mut db), Some(out)) = (Store::client(owner), out) else {
        return RANGE;
    };
    db.shot_page(offset, limit, unsafe { init(out) })
        .err()
        .unwrap_or(0)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_review(
    owner: Handle,
    id: *const u8,
    edit: Option<&ShotReview>,
    out: Option<&mut MaybeUninit<ShotReview>>,
) -> i32 {
    let (Some(mut db), Some(key), Some(out)) =
        (Store::client(owner), unsafe { identifier(id) }, out)
    else {
        return MISUSE;
    };
    db.review(&key, edit, out).err().unwrap_or(0)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_shot_statistics_page(
    owner: Handle,
    from: i64,
    to: i64,
    has_snapshot: bool,
    snapshot: i64,
    has_cursor: bool,
    at: i64,
    id: *const u8,
    limit: u16,
    out: Option<&mut MaybeUninit<StatisticsPage>>,
) -> i32 {
    let (Some(mut db), Some(out)) = (Store::client(owner), out) else {
        return RANGE;
    };
    if !has_snapshot && snapshot != 0 {
        return RANGE;
    }
    let key;
    let cursor = if has_cursor {
        let Some(k) = (unsafe { identifier(id) }) else {
            return RANGE;
        };
        key = k;
        Some((at, key.as_slice()))
    } else {
        if !id.is_null() && unsafe { *id } != 0 {
            return RANGE;
        }
        None
    };
    let query = Statistics {
        from,
        to,
        snapshot: has_snapshot.then_some(snapshot),
        cursor,
        limit,
    };
    db.statistics(query, unsafe { init(out) })
        .err()
        .unwrap_or(0)
}
