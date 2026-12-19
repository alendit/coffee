//! One synchronous loan from the panel task. The driver supplies detached
//! snapshots and scratch storage, and only receives primitive drawing calls.
use super::{
    canvas::{Canvas, coffee_display_paint, thermal::Readings},
    render::{Action, Pass, coffee_display_next},
    text::Words,
};
use crate::{
    Context,
    snapshots::{Cursor, MachineSnapshot, UiCommand},
};
use core::mem::MaybeUninit;

#[repr(C)]
struct Job<'a> {
    pass: Pass<'a>,
    cursor: Cursor,
    chart: MaybeUninit<Readings<'a>>,
    machine: &'a MachineSnapshot,
    temperatures: &'a mut [f64; 60],
    heaters: &'a mut [f64; 60],
    words: &'a mut Words,
    surface: Option<&'a mut Canvas<'a>>,
    stale: bool,
    #[cfg(not(target_arch = "xtensa"))]
    primitive: extern "C" fn(Context, &UiCommand),
}

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_display_primitive(context: Context, command: &UiCommand);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_compose(job: &mut Job<'_>) -> u64 {
    job.pass.select_page();
    loop {
        // SAFETY: the command prefix belongs to the task until this call
        // returns. Cursor and formatting space are separate from the layout.
        let action = unsafe { coffee_display_next(&job.pass, &mut job.cursor, job.words) };
        match (action, job.surface.as_deref_mut()) {
            (Action::Done, None) => return job.cursor.signature,
            (_, None) => return 0,
            (Action::Primitive | Action::Done, Some(canvas)) => {
                let last = matches!(action, Action::Done);
                if last {
                    if !job.stale {
                        return job.cursor.signature;
                    }
                    // Publication can race acquisition. Mark the drawn frame
                    // only, without modifying the retained layout signature.
                    canvas.stale_marker(&mut job.cursor.command);
                }
                #[cfg(target_arch = "xtensa")]
                // SAFETY: the panel consumes the command synchronously.
                unsafe {
                    coffee_display_primitive(canvas.context, &job.cursor.command)
                };
                #[cfg(not(target_arch = "xtensa"))]
                (job.primitive)(canvas.context, &job.cursor.command);
                if last {
                    return job.cursor.signature;
                }
            }
            (Action::Paint, Some(canvas)) => {
                // SAFETY: page references come from the tagged frame.
                unsafe { coffee_display_paint(canvas, Some(&job.pass), Some(&job.cursor), None) };
            }
            (Action::Chart | Action::ChartWithWindows, Some(canvas)) => {
                Readings::panel(
                    &mut job.chart,
                    &job.pass,
                    job.machine,
                    job.temperatures,
                    job.heaters,
                    matches!(action, Action::ChartWithWindows),
                );
                // SAFETY: the chart borrows the initialized sample prefixes
                // and timestamp array until paint returns, before reuse.
                unsafe {
                    coffee_display_paint(canvas, None, None, Some(job.chart.assume_init_ref()))
                };
            }
        }
    }
}
