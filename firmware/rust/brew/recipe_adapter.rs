//! ABI for the single lock-protected recipe owner. The two const views are
//! borrowed only while the caller holds the lock, until the next mutation.
use super::profile::Program;
use super::recipes::{Id, Recipes};
use crate::snapshots::{Recipe, RecipeSlot, RecipeStatus, Snapshot, Start};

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

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_produce(owner: &mut Recipes, kind: u8, at: u64, id: &mut Id) -> bool {
    owner.produce(kind, at, id)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_ack(owner: &mut Recipes, kind: u8, at: u64, id: &Id, queued: bool) {
    owner.acknowledge(kind, at, id, queued)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_update(owner: &mut Recipes, op: u8) -> bool {
    owner.update(op)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_record(owner: &mut Recipes, start: &mut Start, at: u64) {
    owner.record(start, at)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_program(
    owner: &Recipes,
    input: &Snapshot,
    executing: bool,
    live_id: &Id,
    out: &mut Program,
) {
    owner.program(input, executing, live_id, out)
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

use crate::snapshots::{PumpDecision, TraceEntry};

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_publish(
    owner: &mut Recipes,
    status: &PumpDecision,
    start: u64,
    stage: u64,
) {
    owner.publish(status, start, stage);
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_stopped(owner: &mut Recipes, start: u64, reason: &[u8; 64]) {
    owner.stopped(start, reason)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_recipes_trace(owner: &Recipes, reason: u8, out: &mut TraceEntry) {
    *out = owner.trace(reason)
}
