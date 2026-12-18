//! A reservation spans one nonblocking queue send. The consumer may already
//! have taken the event before the producer reacquires the lock.
#![forbid(unsafe_code)]
use super::{Offer, PUMP_ON, REQUEST, RecipeEvent};
use crate::{brew::recipe_adapter as io, pump::state::Access};

const TRACE_PUMP_ON: u8 = 5;

pub(crate) fn brew_lifecycle(
    kind: u8,
    at_us: u64,
    terminal_status: u8,
    thermal_close_reason: u8,
    reason: Option<&[u8; 64]>,
) -> bool {
    let mut event = RecipeEvent {
        kind,
        at_us,
        terminal_status,
        thermal_close_reason,
        ..RecipeEvent::EMPTY
    };
    if kind == REQUEST {
        crate::recorder::start::allocate_id(&mut event.provisional_shot_id);
    }
    let terminal = event.terminal();
    let reason = if terminal { reason } else { None }.unwrap_or(&[0; 64]);
    let trace = {
        let mut access = Access::enter();
        let recipes = access.recipes();
        match recipes.offer(&mut event, reason) {
            Offer::Reject => return false,
            Offer::Duplicate => return true,
            Offer::Send => (kind == PUMP_ON).then(|| recipes.trace(TRACE_PUMP_ON)),
        }
    };
    let mut depth = 0;
    let queued = io::coffee_record_send(&event, reason, trace.as_ref(), &mut depth);
    {
        let mut access = Access::enter();
        if terminal {
            // A successful delivery is acknowledged by the recorder.
            // A full queue can retain just the reserved stop for retry.
            if !queued {
                return access.recipes().receipt(&event, false);
            }
        } else {
            access.recipes().receipt(&event, queued);
        }
        let (high_water, dropped) = access.delivery_counts();
        if queued {
            *high_water = (*high_water).max(depth);
        } else {
            *dropped = dropped.saturating_add(1);
        }
    }
    io::coffee_data_plane_control_owner_wake();
    true
}
