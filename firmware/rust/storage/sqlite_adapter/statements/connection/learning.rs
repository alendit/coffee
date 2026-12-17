//! Borrow inputs for one storage request. Publish an update only after
//! the transaction has committed, including when SQLite rejects a write.
use super::{Handle, MISUSE, Store};
#[cfg(not(target_arch = "xtensa"))]
use crate::snapshots::{ModelFit, StopUpdate};
use crate::snapshots::{StopLearning, TemperatureLearning};
use core::mem::MaybeUninit;
#[cfg(not(target_arch = "xtensa"))]
const RANGE: i32 = 25;

#[cfg(not(target_arch = "xtensa"))]
unsafe fn key<'a>(p: *const u8) -> Option<&'a [u8]> {
    if p.is_null() {
        return None;
    }
    for i in 0..StopLearning::EMPTY.profile_key.len() {
        if unsafe { p.add(i).read() } == 0 {
            return Some(unsafe { core::slice::from_raw_parts(p, i + 1) });
        }
    }
    None
}

#[cfg(not(target_arch = "xtensa"))]
fn publish<T>(
    out: &mut MaybeUninit<T>,
    mut next: T,
    run: impl FnOnce(&mut T) -> Result<(), i32>,
) -> i32 {
    match run(&mut next) {
        Ok(()) => {
            out.write(next);
            0
        }
        Err(code) => code,
    }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_stop_learning_load(
    owner: Handle,
    out: Option<&mut MaybeUninit<StopLearning>>,
) -> i32 {
    let (Some(mut db), Some(out)) = (Store::client(owner), out) else {
        return MISUSE;
    };
    if db.fit_slot().is_some() {
        return 5;
    } // SQLITE_BUSY
    db.load_stop(out.write(StopLearning::EMPTY))
        .err()
        .unwrap_or(0)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_stop_learning_apply(
    owner: Handle,
    update: Option<&StopUpdate>,
    out: Option<&mut MaybeUninit<StopLearning>>,
) -> i32 {
    let (Some(mut db), Some(out), Some(u)) = (Store::client(owner), out, update) else {
        return RANGE;
    };
    publish(out, StopLearning::EMPTY, |s| {
        db.stop_update(s, &u.profile_key, Some(u))
    })
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_stop_learning_reset(
    owner: Handle,
    p: *const u8,
    out: Option<&mut MaybeUninit<StopLearning>>,
) -> i32 {
    let (Some(mut db), Some(out), Some(key)) = (Store::client(owner), out, unsafe { key(p) })
    else {
        return RANGE;
    };
    publish(out, StopLearning::EMPTY, |s| db.stop_update(s, key, None))
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_temperature_learning_load(
    owner: Handle,
    out: Option<&mut MaybeUninit<TemperatureLearning>>,
) -> i32 {
    let (Some(mut db), Some(out)) = (Store::client(owner), out) else {
        return MISUSE;
    };
    if db.fit_slot().is_some() {
        return 5;
    } // SQLITE_BUSY
    db.load_temperature(out.write(TemperatureLearning::EMPTY))
        .err()
        .unwrap_or(0)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_temperature_learning_reset(
    owner: Handle,
    p: *const u8,
    out: Option<&mut MaybeUninit<TemperatureLearning>>,
) -> i32 {
    let (Some(mut db), Some(out), Some(key)) = (Store::client(owner), out, unsafe { key(p) })
    else {
        return RANGE;
    };
    publish(out, TemperatureLearning::EMPTY, |s| {
        db.update_temperature(s, None, key)
    })
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_temperature_model_fit_apply(
    owner: Handle,
    fit: Option<&ModelFit>,
    out: Option<&mut MaybeUninit<TemperatureLearning>>,
) -> i32 {
    let (Some(mut db), Some(out), Some(f)) = (Store::client(owner), out, fit) else {
        return RANGE;
    };
    publish(out, TemperatureLearning::EMPTY, |s| {
        db.update_temperature(s, Some(f), b"\0")
    })
}
