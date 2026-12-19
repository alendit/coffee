//! Synchronous loans from the display task. The context is a fully
//! initialized frame with a tagged page supplied by the UI binding.
use super::observe;
use crate::brew::recipes::Recipes;
use crate::snapshots::{
    DisplayProjection, DisplayTransition, Frame, PlanPage, StageLabels, Statistics,
};

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_recipe_locked(
    book: &Recipes,
    live_start: u64,
    state: &mut DisplayProjection,
    turn: &mut DisplayTransition,
) {
    unsafe { (&*STATE.0.get()).context(&mut state.context) };
    book.display(live_start, state, turn);
}

// The panel lends independent projection and network buffers. The latter is
// the driver's opaque wifi_ap_record_t, borrowed only for the Wi-Fi query.
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_refresh(
    state: &mut DisplayProjection,
    turn: &mut DisplayTransition,
    now: u64,
    network: *mut core::ffi::c_void,
) {
    unsafe extern "C" {
        safe fn coffee_display_wall() -> i64;
        fn coffee_display_wifi(network: *mut core::ffi::c_void) -> bool;
    }
    observe::refresh(
        state,
        turn,
        now,
        || coffee_display_wall(),
        || unsafe { coffee_display_wifi(network) },
    );
}

pub(super) fn publish(model: &Model) {
    super::presentation_adapter::locked(|_| unsafe { (&mut *STATE.0.get()).publish(model) });
}

// Only borrow the member written by projection for this output view.
// Standby uses the zero-initialized statistics slot until a cache arrives.
// This is distinct from the workspace context, where BREW carries labels.
pub(super) enum Output<'a> {
    Brew(&'a crate::snapshots::Goal),
    Plan(&'a PlanPage),
    Statistics(&'a Statistics),
    Other,
}

pub(super) fn output(frame: &Frame) -> Output<'_> {
    use super::model::{BREW, PLAN, STANDBY, STATISTICS};
    unsafe {
        match frame.view {
            BREW => Output::Brew(&frame.page.goal),
            PLAN => Output::Plan(&frame.page.plan),
            STATISTICS | STANDBY => Output::Statistics(&frame.page.statistics),
            _ => Output::Other,
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_display_unchanged(state: &DisplayProjection) -> bool {
    state.unchanged()
}

#[unsafe(no_mangle)]
extern "C" fn coffee_display_remember(state: &mut DisplayProjection) {
    state.remember();
}

pub(super) enum Page<'a> {
    Labels(&'a StageLabels),
    Plan(&'a PlanPage),
    Statistics(&'a Statistics),
    Other,
}

pub(super) fn page(context: &Frame) -> Page<'_> {
    use super::model::{BREW, PLAN, READY, STATISTICS};
    // SAFETY: the binding zeroes the frame before populating the member
    // for the selected view. READY may carry the idle statistics cache.
    unsafe {
        match context.view {
            BREW => Page::Labels(&context.page.stage_labels),
            PLAN => Page::Plan(&context.page.plan),
            STATISTICS | READY => Page::Statistics(&context.page.statistics),
            _ => Page::Other,
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_display_brew_goal(
    frame: &mut Frame,
    recipe: &crate::snapshots::Recipe,
    request: &crate::snapshots::Request,
    loading: &crate::snapshots::Loading,
    stage: Option<&crate::brew::profile::Stage>,
    counted: u16,
) {
    super::goal::brew(frame, recipe, request, loading, stage, counted);
}

use super::projection::Publication;
use crate::snapshots::Model;
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct State(UnsafeCell<Publication>);
// SAFETY: the display driver and VM wrapper hold the data-plane lock
// throughout each *_locked call. Neither retains references to this state.
unsafe impl Sync for State {}
static STATE: State = State(UnsafeCell::new(Publication::EMPTY));

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_context_locked(context: &Frame) {
    unsafe { (&mut *STATE.0.get()).set_context(context) };
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_read_locked(out: &mut MaybeUninit<Model>) -> bool {
    let Some(model) = (unsafe { &*STATE.0.get() }).read() else {
        return false;
    };
    out.write(*model);
    true
}
