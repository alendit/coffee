//! ABI for the single lock-protected recipe owner. The two const views are
//! borrowed only while the caller holds the lock, until the next mutation.
use super::profile::Program;
use super::recipes::Recipes;
use crate::snapshots::RecipeEvent;
use crate::snapshots::{Recipe, RecipeSlot, RecipeStatus, Snapshot};

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_slot(owner: &Recipes, slot: u8) -> &RecipeSlot {
    owner.slot(slot)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_status(owner: &Recipes) -> &RecipeStatus {
    owner.status()
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_select(
    owner: &mut Recipes,
    value: &Recipe,
    program: &Program,
    target: f32,
) {
    owner.select(value, program, target)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_seed_request(owner: &mut Recipes, event: &mut RecipeEvent) -> bool {
    matches!(owner.offer(event, &[0; 64]), super::recipes::Offer::Send)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_update(owner: &mut Recipes, op: u8) -> bool {
    owner.update(op)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_project(owner: &Recipes, out: &mut Snapshot) {
    owner.project(out)
}

// Only host harnesses seed initial observations directly.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_seed_slot(owner: &mut Recipes, slot: u8) -> &mut RecipeSlot {
    owner.seed_slot(slot)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_seed_status(owner: &mut Recipes) -> &mut RecipeStatus {
    owner.seed_status()
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
use crate::snapshots::TraceEntry;

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_publish(
    owner: &mut Recipes,
    status: &crate::snapshots::PumpDecision,
    start: u64,
    stage: u64,
) {
    owner.publish(status, start, stage);
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_stopped(owner: &mut Recipes, start: u64, reason: &[u8; 64]) {
    owner.stopped(start, reason)
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
unsafe extern "C" {
    pub(super) safe fn coffee_record_random(out: &mut [u8; 16]);
    pub(super) safe fn coffee_record_send(
        event: &RecipeEvent,
        reason: &[u8; 64],
        trace: Option<&TraceEntry>,
        depth: &mut u32,
    ) -> bool;
    pub(super) safe fn coffee_data_plane_control_owner_wake();
}

// The standalone replay supplies a bounded C string. The production brew
// worker passes its own zero-padded stop reason directly.
#[cfg(all(not(target_arch = "xtensa"), feature = "lifecycle-host"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_brew_lifecycle(
    kind: u8,
    at: u64,
    status: u8,
    close: u8,
    text: *const u8,
) -> bool {
    let mut reason = [0; 64];
    if !text.is_null() {
        for (i, dst) in reason.iter_mut().take(63).enumerate() {
            *dst = unsafe { text.add(i).read() };
            if *dst == 0 {
                break;
            }
        }
    }
    super::recipes::delivery::brew_lifecycle(kind, at, status, close, Some(&reason))
}
