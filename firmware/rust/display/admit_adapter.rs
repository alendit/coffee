//! Synchronous parser bindings. The parser holds the entire command buffer.
use super::admit::{self, op::MAX_COMMANDS};
use crate::snapshots::UiCommand;

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_display_link(buffer: *mut UiCommand, count: usize) -> i32 {
    if buffer.is_null() || !(1..=MAX_COMMANDS).contains(&count) {
        return -1;
    }
    // SAFETY: the parser has exclusive access to count initialized records.
    let commands = unsafe { core::slice::from_raw_parts_mut(buffer, count) };
    admit::link(commands)
}

// The host also exercises primitive validation with arbitrary panel dimensions.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_display_validate(
    buffer: *const UiCommand,
    count: usize,
    width: u16,
    height: u16,
    graph: bool,
) -> bool {
    if buffer.is_null() || !(1..=MAX_COMMANDS).contains(&count) {
        return false;
    }
    // SAFETY: the borrowed input cannot change during admission.
    let commands = unsafe { core::slice::from_raw_parts(buffer, count) };
    admit::valid(commands, width, height, graph)
}
