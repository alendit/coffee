//! Host adapter for the deployed C test vectors. Firmware links neither
//! the callback table nor the old command/result translation.
use super::{Record, Step, coffee_ota_record_valid, confirm, record, recover};
use core::{ffi::c_void, mem::MaybeUninit};
type Context = *mut c_void;
type Store = unsafe extern "C" fn(Context, &Record) -> bool;
type Image = unsafe extern "C" fn(Context, i32, &Record) -> bool;
type Boot = unsafe extern "C" fn(Context) -> bool;
#[repr(C)]
struct Ops {
    persist: Option<Store>,
    check: Option<Image>,
    write: Option<Image>,
    verify: Option<Image>,
    select: Option<Boot>,
    mark: Option<Boot>,
}
type Error<'a> = Option<&'a mut MaybeUninit<i32>>;
fn finish(error: Error<'_>, result: i32) -> i32 {
    if let Some(out) = error {
        out.write(if result < 0 { -result } else { 0 });
    }
    result.max(-1)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_ota_record_set_backup(
    current: Option<&mut Record>,
    size: u32,
    sha: *const u8,
    ops: Option<&Ops>,
    ctx: Context,
) -> bool {
    let (
        Some(r),
        Some(Ops {
            persist: Some(save),
            check: Some(check),
            ..
        }),
    ) = (current, ops)
    else {
        return false;
    };
    let mut next = MaybeUninit::uninit();
    if !unsafe { record::prepare_backup(Some(r), size, sha, &mut next) } {
        return false;
    }
    let next = unsafe { next.assume_init_ref() };
    if !unsafe { check(ctx, 2, next) && save(ctx, next) } {
        return false;
    }
    *r = *next;
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_ota_recovery_step(
    current: Option<&mut Record>,
    slot: i32,
    release: *const u8,
    ops: Option<&Ops>,
    ctx: Context,
    error: Error<'_>,
) -> i32 {
    let (
        Some(r),
        Some(Ops {
            persist: Some(save),
            check: Some(check),
            write: Some(write),
            verify: Some(verify),
            select: Some(select),
            ..
        }),
    ) = (current, ops)
    else {
        return finish(error, -1);
    };
    if !coffee_ota_record_valid(Some(r)) {
        return finish(error, -1);
    }
    let id = unsafe { record::read_id(release) };
    let plan = recover(
        r.phase,
        slot,
        id == Some(&r.candidate),
        id == Some(&r.previous),
    );
    let mut next = *r;
    let result = plan.execute(r, &mut next, |step, record| unsafe {
        match step {
            Step::CheckCandidate => check(ctx, 1, record),
            Step::CheckBackup => check(ctx, 2, record),
            Step::WriteCandidate => write(ctx, 1, record),
            Step::WriteBackup => write(ctx, 2, record),
            Step::VerifyCandidate => verify(ctx, 1, record),
            Step::VerifyBackup => verify(ctx, 2, record),
            Step::SelectSlot => select(ctx),
            _ => step.journal() && save(ctx, record),
        }
    });
    finish(error, result)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_ota_confirm_running_main(
    current: Option<&mut Record>,
    release: *const u8,
    ops: Option<&Ops>,
    ctx: Context,
    error: Error<'_>,
) -> i32 {
    let (
        Some(r),
        Some(Ops {
            persist: Some(save),
            mark: Some(mark),
            ..
        }),
    ) = (current, ops)
    else {
        return finish(error, -1);
    };
    if !coffee_ota_record_valid(Some(r)) {
        return finish(error, -1);
    }
    let Some(id) = (unsafe { record::read_id(release) }) else {
        return finish(error, -1);
    };
    let plan = confirm(r.phase, id == &r.candidate, id == &r.previous);
    let mut next = *r;
    let result = plan.execute(r, &mut next, |step, record| unsafe {
        match step {
            Step::MarkValid => mark(ctx),
            _ => step.journal() && save(ctx, record),
        }
    });
    finish(error, result)
}
