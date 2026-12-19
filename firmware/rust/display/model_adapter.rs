//! Initialize the supplied C buffers directly in place.
use super::model;
use crate::snapshots::Model;
#[unsafe(no_mangle)]
pub(super) extern "C" fn coffee_display_model_init(out: &mut core::mem::MaybeUninit<Model>) {
    // SAFETY: all fields are numeric storage. Initialize directly in the
    // caller's block so the display task never stacks a complete model.
    let model = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    model::initialize(model);
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn coffee_display_graph_clear(
    out: &mut core::mem::MaybeUninit<crate::snapshots::Graph>,
) {
    // SAFETY: graph storage is entirely byte arrays. Accept uninitialized
    // C destinations as well as an existing frame.
    let graph = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    graph.clear();
}
