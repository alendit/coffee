//! Pin the recipe and identity under one short lock. Entropy and wall
//! clock reads happen outside it, including on an unconfigured machine.
#![forbid(unsafe_code)]
use super::{Start, bridge as io, capture_time};
use crate::pump::state::Access;

pub(crate) fn allocate_id(id: &mut [u8; 33]) {
    let mut random = [0; 16];
    io::coffee_record_random(&mut random);
    let digits = b"0123456789abcdef";
    for (i, &byte) in random.iter().enumerate() {
        id[i * 2] = digits[usize::from(byte >> 4)];
        id[i * 2 + 1] = digits[usize::from(byte & 15)];
    }
    id[32] = 0;
}

fn timestamp(at: u64) -> Option<i64> {
    let mut seconds = 0;
    let mut micros = 0;
    let before = io::coffee_record_clock();
    let known = io::coffee_record_wall(&mut seconds, &mut micros);
    let after = io::coffee_record_clock();
    // An unsynchronized RTC is not a recorded shot date.
    const LAST_SECOND: i64 = i64::MAX / 1_000_000;
    if !known || !(1_577_836_800..=LAST_SECOND).contains(&seconds) {
        return None;
    }
    let wall = (seconds * 1_000_000).checked_add(i64::from(micros))?;
    let midpoint = before + after.checked_sub(before)? / 2;
    Some(capture_time(wall, midpoint, at))
}

pub(super) fn capture(at: u64, start: &mut Start) -> bool {
    if at == 0 {
        return false;
    }
    *start = Start::EMPTY;
    allocate_id(&mut start.id);
    let ready = {
        let mut guard = Access::enter();
        let (recipes, stop) = guard.record_parts();
        recipes.record(start, at, stop);
        crate::identity_adapter::for_brew(&guard).record(start);
        let ready = start.runtime_id[0] != 0
            && start.firmware_revision[0] != 0
            && start.profile_revision[0] != 0;
        if ready {
            guard.recipes().recorded();
        }
        ready
    };
    start.start_monotonic_us = at;
    start.metric_definition_revision = 1;
    start.start_utc_us = timestamp(at).unwrap_or(0);
    ready
}
