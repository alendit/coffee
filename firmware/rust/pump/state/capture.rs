//! Two fixed PSRAM buffers. Brew records the observations. A dimmer receipt
//! may arrive after the terminal snapshot. Storage can only take a complete
//! record, and returns it without taking the data-plane lock across SQLite.
#![forbid(unsafe_code)]

use super::{Id, capture_adapter as port};
use crate::capture_preference_adapter::{NO_MEM, Preference};
const SETTING: Preference = Preference::new(c"coffee_flow_dbg");
use crate::pump::{Model, Settings, learn::Learning, port::copy};
use crate::recorder::same_id;
use crate::snapshots::{DebugSlot, DebugSnapshot, DebugStatus, PumpDebug, PumpReceipt, Recipe};

const FREE: u8 = 0;
const ACTIVE: u8 = 1;
use crate::pump::wire::{READY, VERSION};
const ENDING: u8 = 3;
const UPDATED: u16 = 1 << 6;
pub(super) type Pool = [DebugSlot; 2];
const _: () = assert!(size_of::<Pool>() <= 512 * 1024);
type Slot = &'static mut DebugSlot;

pub(super) struct Observation<'a> {
    pub shot: &'a Id,
    pub revision: u32,
    pub model_revision: u32,
    pub start: u64,
    pub at: u64,
    pub settings: &'a Settings,
    pub model: &'a Model,
    pub posterior: &'a Learning,
}

impl Observation<'_> {
    fn record(&self, out: &mut DebugSnapshot, runtime: &[u8; 65], recipe: Option<&Recipe>) {
        out.format_version = VERSION;
        out.flags =
            u16::from(self.settings.enabled != 0) | (u16::from(self.posterior.valid != 0) << 1);
        // Keep the entire wire tail deterministic on slot reuse.
        out.runtime_id.fill(0);
        out.shot_id.fill(0);
        out.recipe_id.fill(0);
        copy(&mut out.runtime_id, runtime);
        copy(&mut out.shot_id, self.shot);
        out.recipe_revision = 0;
        if let Some(recipe) = recipe {
            copy(&mut out.recipe_id, &recipe.id);
            out.recipe_revision = recipe.revision;
        }
        out.flow_revision = self.revision;
        out.model_revision = self.model_revision;
        out.shot_start_us = self.start;
        out.captured_us = self.at;
        out.settings = *self.settings;
        out.model = *self.model;
        out.posterior = *self.posterior;
    }
}

pub(super) struct Capture {
    slots: [Option<Slot>; 2],
    status: DebugStatus,
    setting_error: Option<i32>,
}

// The single VM serializes attachment and preference writes. Neither a
// reattach nor a status read retries a failed boot read or PSRAM allocation.
pub(crate) fn restore_setting() -> i32 {
    if let Some(error) = port::settings(|state| state.setting_error) {
        return error;
    }
    let error = match SETTING.read() {
        Ok(enabled) if !port::apply(enabled) => NO_MEM,
        Ok(_) => 0,
        Err(error) => error,
    };
    port::settings(|state| state.setting_error = Some(error));
    error
}

// Admission failure leaves both the previous error and NVS untouched.
// Preserve the live transition order, including rollback on a failed commit.
// Once admitted, the pool stays installed, so rollback cannot allocate.
pub(super) fn set_enabled(enabled: bool) -> Option<i32> {
    restore_setting();
    let previous = port::settings(|state| state.status.enabled != 0);
    if !port::apply(enabled) {
        return None;
    }
    let error = match SETTING.write(enabled) {
        Ok(()) => 0,
        Err(error) => {
            port::apply(previous);
            error
        }
    };
    port::settings(|state| state.setting_error = Some(error));
    Some(error)
}

pub(crate) struct Sealed {
    index: usize,
    slot: Slot,
}

impl Sealed {
    pub(crate) fn record(&self) -> &DebugSlot {
        self.slot
    }
}

impl Capture {
    pub const EMPTY: Self = Self {
        slots: [None, None],
        setting_error: None,
        status: DebugStatus {
            decision_capacity: DebugSlot::EMPTY.decisions.len() as u32,
            command_capacity: DebugSlot::EMPTY.commands.len() as u32,
            ..DebugStatus::EMPTY
        },
    };

    pub fn install(&mut self, [first, second]: &'static mut Pool) {
        self.slots = [Some(first), Some(second)];
    }

    pub fn configure(&mut self, enabled: bool) {
        self.status.enabled = enabled as u8;
        if enabled {
            self.status.error.fill(0);
        }
    }

    pub fn status(&self, dest: &mut DebugStatus) {
        *dest = self.status;
        for slot in self.slots.iter().flatten() {
            if slot.state == ACTIVE {
                dest.active = 1;
                dest.active_shot_id = slot.start_snapshot.shot_id;
            }
        }
    }

    pub fn snapshot(
        &mut self,
        index: &mut i8,
        begin: bool,
        observation: &Observation<'_>,
        runtime: &[u8; 65],
        recipe: Option<&Recipe>,
    ) {
        if begin {
            if self.status.enabled == 0 {
                return;
            }
            for (i, entry) in self.slots.iter_mut().enumerate() {
                let Some(slot) = entry.as_deref_mut().filter(|s| s.state == FREE) else {
                    continue;
                };
                slot.end_snapshot_valid = 0;
                slot.next_sequence = 1;
                slot.decision_count = 0;
                slot.command_count = 0;
                slot.pending_commands = 0;
                slot.dropped_decisions = 0;
                slot.dropped_commands = 0;
                observation.record(&mut slot.start_snapshot, runtime, recipe);
                slot.state = ACTIVE;
                *index = i as i8;
                return;
            }
            *index = -1;
        } else {
            let old = core::mem::replace(index, -1);
            let Some(slot) = self
                .slots
                .get_mut(old as usize)
                .and_then(Option::as_deref_mut)
            else {
                return;
            };
            if slot.state != ACTIVE || !same_id(&slot.start_snapshot.shot_id, observation.shot) {
                return;
            }
            observation.record(&mut slot.end_snapshot, runtime, recipe);
            slot.end_snapshot_valid = 1;
            if self.status.enabled != 0 {
                slot.state = if slot.pending_commands == 0 {
                    READY
                } else {
                    ENDING
                };
                return;
            }
            slot.state = FREE;
        }
        self.status.dropped_shots = self.status.dropped_shots.saturating_add(1);
    }

    pub fn decision(&mut self, index: i8, shot: &Id, decision: &PumpDebug) {
        let Some(slot) = self
            .slots
            .get_mut(index as usize)
            .and_then(Option::as_deref_mut)
        else {
            return;
        };
        if self.status.enabled == 0
            || slot.state != ACTIVE
            || !same_id(&slot.start_snapshot.shot_id, shot)
        {
            return;
        }
        let count = slot.decision_count as usize;
        let before = slot
            .decisions
            .get(count.wrapping_sub(1))
            .map_or(slot.start_snapshot.posterior.independent, |v| {
                v.independent_observations
            });
        if let Some(out) = slot.decisions.get_mut(count) {
            *out = *decision;
            if out.independent_observations > before {
                out.flags |= UPDATED;
            }
            out.sequence = slot.next_sequence;
            slot.next_sequence += 1;
            slot.decision_count += 1;
        } else {
            slot.dropped_decisions = slot.dropped_decisions.wrapping_add(1);
            self.status.dropped_decisions = self.status.dropped_decisions.saturating_add(1);
        }
    }

    pub fn reserve(&mut self, shot: &Id) -> bool {
        if self.status.enabled == 0 || shot[0] == 0 {
            return false;
        }
        for slot in self.slots.iter_mut().flatten() {
            if slot.state == ACTIVE && same_id(&slot.start_snapshot.shot_id, shot) {
                let Some(count) = slot.pending_commands.checked_add(1) else {
                    return false;
                };
                slot.pending_commands = count;
                return true;
            }
        }
        false
    }

    pub fn complete(&mut self, shot: &Id, receipt: Option<&PumpReceipt>) {
        for slot in self.slots.iter_mut().flatten() {
            if !matches!(slot.state, ACTIVE | ENDING)
                || slot.pending_commands == 0
                || !same_id(&slot.start_snapshot.shot_id, shot)
            {
                continue;
            }
            if let Some(receipt) = receipt {
                if let Some(out) = slot
                    .commands
                    .get_mut(slot.command_count as usize)
                    .filter(|_| self.status.enabled != 0)
                {
                    *out = *receipt;
                    out.sequence = slot.next_sequence;
                    slot.next_sequence += 1;
                    slot.command_count += 1;
                } else if slot.dropped_commands != u32::MAX {
                    slot.dropped_commands += 1;
                    self.status.dropped_commands = self.status.dropped_commands.saturating_add(1);
                }
            }
            slot.pending_commands -= 1;
            if slot.state == ENDING && slot.pending_commands == 0 {
                slot.state = READY;
            }
            break;
        }
    }

    pub fn take(&mut self, busy: bool) -> Option<Sealed> {
        if busy {
            return None;
        }
        for (index, entry) in self.slots.iter_mut().enumerate() {
            if entry.as_ref().is_some_and(|s| s.state == READY) {
                return Some(Sealed {
                    index,
                    slot: entry.take()?,
                });
            }
        }
        None
    }

    pub fn restore(&mut self, sealed: Sealed, result: Option<i32>) -> bool {
        const SQLITE_BUSY: i32 = 5;
        let done = result.is_some_and(|rc| rc != SQLITE_BUSY);
        if done {
            sealed.slot.state = FREE;
            if result == Some(0) {
                self.status.error.fill(0);
            } else {
                self.status.storage_errors = self.status.storage_errors.saturating_add(1);
                copy(&mut self.status.error, b"flow debug store failed");
            }
        }
        if let Some(entry) = self.slots.get_mut(sealed.index) {
            *entry = Some(sealed.slot);
        }
        done
    }
}
