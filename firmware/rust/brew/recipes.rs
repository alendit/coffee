//! The editable selection, request and live recording have separate lifetimes.
//! All transitions run under the existing data-plane lock. No driver is called here.
#![forbid(unsafe_code)]

use crate::brew::profile::Program;
use crate::recorder::same_id;
#[cfg(any(target_arch = "xtensa", feature = "record-host"))]
use crate::snapshots::Start;
#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
use crate::snapshots::TraceEntry;
use crate::snapshots::{PumpDecision, RecipeEvent};
use crate::snapshots::{Recipe, RecipeSlot, RecipeStatus, Request, Snapshot};

include!(concat!(env!("OUT_DIR"), "/recipe_commands.rs"));
pub(super) type Id = [u8; ID_BYTES];

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
pub(crate) mod delivery;

pub(super) enum Offer {
    Reject,
    Duplicate,
    Send,
}

#[repr(C)]
pub(crate) struct Recipes {
    selected: RecipeSlot,
    requested: RecipeSlot,
    live: RecipeSlot,
    status: RecipeStatus,
    terminal: Terminal,
}

const _: () = assert!(size_of::<Recipes>() <= STORAGE_BYTES && align_of::<Recipes>() <= 8);

#[derive(PartialEq, Eq)]
#[repr(u8)]
enum Delivery {
    Empty = 0,
    Queued,
    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    Deferred,
}

#[repr(C)]
struct Terminal {
    event: RecipeEvent,
    reason: [u8; 64],
    delivery: Delivery,
}

#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
pub(crate) struct Deferred {
    pub event: RecipeEvent,
    pub reason: [u8; 64],
    pub wait_start: bool,
}

impl RecipeEvent {
    fn terminal(&self) -> bool {
        matches!(self.kind, STOP | WEIGHT_STOP)
    }

    fn valid(&self) -> bool {
        if self.at_us == 0 {
            return false;
        }
        if !self.terminal() {
            return self.terminal_status == 0 && self.thermal_close_reason == THERMAL_CLOSE_NONE;
        }
        match self.terminal_status {
            COMPLETE => self.thermal_close_reason == THERMAL_CLOSE_NONE,
            INTERRUPTED => {
                self.kind == STOP && self.thermal_close_reason <= THERMAL_CLOSE_OWNER_REVOKED
            }
            _ => false,
        }
    }

    fn matches(&self, other: &Self) -> bool {
        self.at_us == other.at_us
            && self.kind == other.kind
            && self.terminal_status == other.terminal_status
            && self.thermal_close_reason == other.thermal_close_reason
            && self.provisional_shot_id == other.provisional_shot_id
    }
}

impl RecipeSlot {
    fn set(&mut self, recipe: &Recipe, program: &Program, target: f32) {
        self.recipe = *recipe;
        if program.version == 0 {
            self.program.version = 0;
        } else {
            self.program = *program;
        }
        self.yield_g = target;
    }

    #[cfg(any(target_arch = "xtensa", feature = "record-host"))]
    fn unspecified(&mut self) {
        const UNSPECIFIED: Recipe = {
            let mut value = Recipe::EMPTY;
            let mut i = 0;
            while i < b"unspecified".len() {
                value.id[i] = b"unspecified"[i];
                value.name[i] = b"Unspecified"[i];
                i += 1;
            }
            value.revision = 1;
            value.pump_strength_percent = DEFAULT_PERCENT;
            value.is_unspecified = 1;
            value
        };
        self.recipe = UNSPECIFIED;
        self.program.version = 0;
        self.yield_g = 0.0;
    }
}

macro_rules! copy_targets {
    ($from:ident, $to:ident) => {
        $to.profile_kind = $from.profile_kind;
        $to.preinfusion_enabled = $from.preinfusion_enabled;
        $to.preinfusion_start_percent = $from.preinfusion_start_percent;
        $to.pump_strength_percent = $from.pump_strength_percent;
        $to.preinfusion_target_pressure_mbar = $from.preinfusion_target_pressure_mbar;
        $to.target_time_s = $from.target_time_s;
        $to.target_output_g = $from.target_output_g;
        $to.bloom_duration_s = $from.bloom_duration_s;
        $to.pressurized_bloom_duration_s = $from.pressurized_bloom_duration_s;
    };
}

impl Recipes {
    // The selection can change while a shot runs. Take a single stage and
    // its mask only when the progress receipt names the executing program.
    #[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
    pub(crate) fn display(
        &self,
        live_start: u64,
        state: &mut crate::snapshots::DisplayProjection,
        turn: &mut crate::snapshots::DisplayTransition,
    ) {
        use crate::recorder::constants::LIVE_MACHINE;
        let pending = self.status.recording_pending != 0;
        state.recipe = if pending {
            self.requested.recipe
        } else if state.input.shot_live.phase == LIVE_MACHINE {
            self.live.recipe
        } else {
            self.selected.recipe
        };
        let progress = &self.status.progress;
        if state.model.machine_start_us != 0
            && state.model.machine_start_us == progress.stopped_shot_us
        {
            turn.stop_reason = progress.stop_reason;
        }
        let start = progress.shot_start_us;
        turn.stage_start_us = start;
        let count = progress.entries;
        if count == 0 || count as usize > progress.stage_start_ms.len() {
            return;
        }
        turn.entries = count;
        for (dst, src) in state
            .model
            .frame
            .stage_start_ms
            .iter_mut()
            .zip(&progress.stage_start_ms)
            .take(count as usize)
        {
            *dst = *src;
        }
        if start == 0 || (start == state.stage_shot_us && count == state.stage_number) {
            return;
        }
        let (owner, program) = if pending {
            (
                self.status.request.execution_start_us,
                &self.requested.program,
            )
        } else {
            (live_start, &self.live.program)
        };
        if start == owner
            && let Some((stage, mask)) = program.executing_stage(count)
        {
            state.stage = *stage;
            state.counted = mask;
            state.stage_shot_us = start;
            state.stage_number = count;
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    pub(crate) fn select(&mut self, value: &Recipe, program: &Program, target: f32) {
        self.selected.set(value, program, target);
    }

    pub(super) fn slot(&self, which: u8) -> &RecipeSlot {
        match which {
            1 => &self.requested,
            2 => &self.live,
            _ => &self.selected,
        }
    }

    #[cfg(not(target_arch = "xtensa"))]
    pub(super) fn seed_slot(&mut self, which: u8) -> &mut RecipeSlot {
        match which {
            1 => &mut self.requested,
            2 => &mut self.live,
            _ => &mut self.selected,
        }
    }

    #[cfg(not(target_arch = "xtensa"))]
    pub(super) fn seed_status(&mut self) -> &mut RecipeStatus {
        &mut self.status
    }

    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    pub(crate) fn active_recipe(&self) -> Option<&Recipe> {
        (self.status.live_valid != 0).then_some(&self.live.recipe)
    }

    pub(crate) fn status(&self) -> &RecipeStatus {
        &self.status
    }

    fn begin(&mut self, at: u64, id: &Id) -> bool {
        let request = &mut self.status.request;
        if request.valid != 0 {
            return false;
        }
        let s = &self.selected;
        self.requested.set(&s.recipe, &s.program, s.yield_g);
        let recipe = &self.requested.recipe;
        *request = Request::EMPTY;
        request.valid = 1;
        request.requested_us = at;
        request.target_temperature_c = recipe.target_temperature_c;
        if self.requested.program.version != 0 {
            request.profile_entry_temperature_c = self.requested.program.stages[0].temperature;
        }
        if recipe.target_output_g.is_finite()
            && recipe.target_time_s.is_finite()
            && recipe.target_time_s > 0.0
        {
            request.target_flow_g_s = recipe.target_output_g / recipe.target_time_s;
        }
        copy_targets!(recipe, request);
        request.recipe_revision = recipe.revision;
        request.recipe_id = recipe.id;
        request.shot_id = *id;
        self.status.recording_pending = 1;
        true
    }

    // Reserve a single terminal while the queue operation runs unlocked.
    // Other stops may queue, but cannot take over this retry slot.
    pub(super) fn offer(&mut self, event: &mut RecipeEvent, reason: &[u8; 64]) -> Offer {
        if !event.valid() || !self.produce(event.kind, event.at_us, &mut event.provisional_shot_id)
        {
            return Offer::Reject;
        }
        if event.terminal() {
            if self.terminal.delivery == Delivery::Empty {
                self.terminal.event = *event;
                self.terminal.reason = *reason;
                self.terminal.delivery = Delivery::Queued;
            } else if self.terminal.event.matches(event) {
                return Offer::Duplicate;
            }
        }
        Offer::Send
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    pub(crate) fn deferred(&self, timer_owned: bool, out: &mut Deferred) -> bool {
        if self.terminal.delivery != Delivery::Deferred {
            return false;
        }
        out.event = self.terminal.event;
        out.reason = self.terminal.reason;
        out.wait_start = !timer_owned
            && self.status.recording_pending != 0
            && self.status.request.requested_us <= out.event.at_us;
        true
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    pub(crate) fn take_recovery(&mut self, out: &mut RecipeEvent) -> Option<(u64, u64)> {
        let request = &mut self.status.request;
        if request.valid == 0 || request.recording_update_pending == 0 {
            return None;
        }
        request.recording_update_pending = 0;
        *out = RecipeEvent {
            kind: REQUEST,
            at_us: request.requested_us,
            provisional_shot_id: request.shot_id,
            ..RecipeEvent::EMPTY
        };
        Some((request.admission_us, request.execution_start_us))
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    pub(crate) fn receipt(&mut self, event: &RecipeEvent, accepted: bool) -> bool {
        if event.terminal() {
            let tracked =
                self.terminal.delivery != Delivery::Empty && self.terminal.event.matches(event);
            if !accepted {
                if tracked {
                    self.terminal.delivery = Delivery::Deferred;
                }
                return tracked;
            }
            if tracked {
                self.terminal.delivery = Delivery::Empty;
            }
        }
        self.acknowledge(
            event.kind,
            event.at_us,
            &event.provisional_shot_id,
            accepted,
        );
        true
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    pub(crate) fn provisional(&self, event: &RecipeEvent, start: &mut Start) -> bool {
        let request = &self.status.request;
        if event.kind != REQUEST
            || self.status.recording_pending == 0
            || request.requested_us != event.at_us
            || request.shot_id[0] == 0
            || !same_id(&request.shot_id, &event.provisional_shot_id)
        {
            return false;
        }
        start.id = request.shot_id;
        start.recipe_id = self.requested.recipe.id;
        start.recipe_revision = self.requested.recipe.revision;
        start.preinfusion_enabled = self.requested.recipe.preinfusion_enabled;
        start.requested_monotonic_us = event.at_us;
        start.start_monotonic_us = event.at_us;
        start.metric_definition_revision = 1;
        true
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    pub(crate) fn start_matches(&self, event: &RecipeEvent) -> bool {
        let request = &self.status.request;
        event.kind == START
            && request.execution_start_us == event.at_us
            && same_id(&request.shot_id, &event.provisional_shot_id)
    }

    fn produce(&mut self, kind: u8, at: u64, id: &mut Id) -> bool {
        let r = &mut self.status.request;
        match kind {
            REQUEST => return self.begin(at, id),
            ADMISSION | START => {
                if r.valid == 0 || at < r.requested_us {
                    return false;
                }
                if kind == ADMISSION {
                    r.admission_us = at;
                } else {
                    r.execution_start_us = at;
                }
            }
            STOP | WEIGHT_STOP => {
                if at < r.requested_us {
                    return true;
                }
                // Execution can end before telemetry consumes the queued start.
                r.valid = 0;
            }
            CANCEL | NORMAL_START | PUMP_ON => {}
            _ => return false,
        }
        *id = r.shot_id;
        true
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    fn acknowledge(&mut self, kind: u8, at: u64, id: &Id, queued: bool) {
        let r = &mut self.status.request;
        if at < r.requested_us || !same_id(&r.shot_id, id) {
            return;
        }
        match kind {
            CANCEL => {
                *r = Request::EMPTY;
                self.status.recording_pending = 0;
            }
            STOP | WEIGHT_STOP => {
                r.valid = 0;
                self.status.recording_pending = 0;
            }
            REQUEST | ADMISSION | START if !queued && r.valid != 0 => {
                r.recording_update_pending = 1
            }
            _ => {}
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    pub(crate) fn initial(&mut self) -> &Recipe {
        self.selected.unspecified();
        &self.selected.recipe
    }

    pub(super) fn update(&mut self, op: u8) -> bool {
        match op {
            FINISH => self.status.request.valid = 0,
            CLEAR_LIVE => {
                if self.status.live_valid != 0 {
                    self.status.live_valid = 0;
                    self.live.recipe = Recipe::EMPTY;
                }
            }
            _ => return false,
        }
        true
    }

    #[cfg(any(target_arch = "xtensa", feature = "record-host"))]
    pub(crate) fn recorded(&mut self) {
        self.status.recording_pending = 0;
    }

    #[cfg(any(target_arch = "xtensa", feature = "record-host"))]
    pub(crate) fn record(
        &mut self,
        start: &mut Start,
        at: u64,
        stop: &mut crate::snapshots::DriveStop,
    ) {
        let pending = self.status.recording_pending != 0;
        if !pending {
            *stop = crate::snapshots::DriveStop::EMPTY;
        }
        let r = &self.status.request;
        start.requested_monotonic_us = if pending { r.requested_us } else { at };
        if pending && r.shot_id[0] != 0 {
            start.id = r.shot_id;
        }
        let pinned = &self.requested;
        if pending && pinned.recipe.id[0] != 0 {
            self.live
                .set(&pinned.recipe, &pinned.program, pinned.yield_g);
        } else if !pending
            && self.selected.recipe.id[0] != 0
            && self.selected.recipe.profile_kind != STAGES
        {
            self.live.recipe = self.selected.recipe;
            self.live.program.version = 0;
            self.live.yield_g = 0.0;
        } else {
            self.live.unspecified();
        }
        self.status.live_valid = 1;
        start.recipe_id = self.live.recipe.id;
        start.recipe_id[ID_BYTES - 1] = 0;
        start.recipe_revision = self.live.recipe.revision;
        start.preinfusion_enabled = self.live.recipe.preinfusion_enabled;
    }

    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    pub(crate) fn program(
        &self,
        input: &Snapshot,
        executing: bool,
        live_id: &Id,
        out: &mut Program,
    ) {
        if executing && same_id(&self.status.request.shot_id, &input.native_request.shot_id) {
            *out = self.requested.program;
        } else if self.status.live_valid != 0
            && self.live.program.version != 0
            && same_id(&input.shot_live.shot_id, live_id)
        {
            *out = self.live.program;
        } else {
            out.version = 0;
        }
    }

    pub(crate) fn stop_target(
        &self,
        live: &crate::snapshots::Live,
        native_timer: bool,
        out: &mut crate::snapshots::DriveTelemetry,
    ) {
        let request = &self.status.request;
        let (target, valid, profile) = if native_timer {
            if request.valid != 0
                && request.execution_start_us == live.start_monotonic_us
                && same_id(&request.shot_id, &live.shot_id)
            {
                let staged = request.profile_kind == STAGES;
                let target = if staged {
                    self.requested.yield_g
                } else {
                    request.target_output_g
                };
                let valid = target.is_finite() && target > 0.0;
                (target, valid, staged && valid)
            } else {
                (0.0, false, false)
            }
        } else if self.status.live_valid != 0 && live.phase != crate::recorder::constants::LIVE_IDLE
        {
            let recipe = &self.live.recipe;
            let target = if recipe.profile_kind == STAGES {
                self.live.yield_g
            } else {
                recipe.target_output_g
            };
            (
                target,
                recipe.is_unspecified == 0 && target.is_finite() && target > 0.0,
                self.live.yield_g > 0.0,
            )
        } else {
            (0.0, false, self.selected.yield_g > 0.0)
        };
        out.target = target;
        out.target_valid = valid as u8;
        out.profile_yield_requested = profile as u8;
    }

    pub(crate) fn publish(&mut self, decision: &PumpDecision, start: u64, stage: u64) {
        let p = &mut self.status.progress;
        p.decision = *decision;
        if decision.profile_active == 0 {
            return;
        }
        if p.shot_start_us != start {
            p.shot_start_us = start;
            p.entries = 1;
            p.stage_start_ms[0] = 0;
        }
        if decision.profile_stage == p.entries {
            if let Some(slot) = p.stage_start_ms.get_mut(usize::from(p.entries)) {
                *slot = (stage.wrapping_sub(start) / 1000) as u32;
                p.entries += 1;
            }
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "event-host"))]
    pub(crate) fn stopped(&mut self, start: u64, reason: &[u8; 64]) {
        self.status.progress.stopped_shot_us = start;
        self.status.progress.stop_reason = *reason;
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    pub(crate) fn trace(&self, reason: u8) -> TraceEntry {
        let d = &self.status.progress.decision;
        TraceEntry {
            stage: d.profile_stage,
            pump: d.profile_pump,
            target: d.profile_target,
            water_ml: d.profile_water_ml,
            reason,
            ..TraceEntry::EMPTY
        }
    }

    pub(super) fn project(&self, out: &mut Snapshot) {
        out.selected_recipe_valid = u8::from(self.selected.recipe.id[0] != 0);
        out.selected_recipe_target_temperature_c = self.selected.recipe.target_temperature_c;
        let r = &self.status.request;
        out.native_request = *r;
        let pump = &mut out.pump_recipe;
        if r.valid != 0 {
            copy_targets!(r, pump);
            pump.recipe_revision = r.recipe_revision;
            pump.recipe_id = r.recipe_id;
            pump.shot_id = r.shot_id;
        } else if self.status.live_valid != 0 {
            let recipe = &self.live.recipe;
            copy_targets!(recipe, pump);
            pump.recipe_revision = recipe.revision;
            pump.recipe_id = recipe.id;
            pump.shot_id = out.shot_live.shot_id;
        } else {
            return;
        }
        pump.valid = 1;
        out.preinfusion_enabled = pump.preinfusion_enabled;
        if pump.profile_kind == STAGES {
            out.pump_decision = self.status.progress.decision;
        }
    }
}
