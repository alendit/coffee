//! Single display owner. Only a successfully acquired layout can change
//! the retained signature. A failed mailbox read cannot wake a blank panel.
mod orientation;
use super::*;
use crate::Context;
use calendar::{Schedule, allows_sleep};
use core::ptr::NonNull;
use presentation_adapter::{clock, locked};

#[repr(u8)]
#[derive(Default)]
enum Operation {
    #[default]
    Open,
    Delay,
    Refresh,
    SoundSample,
    Playing,
    Volume,
    StopSpeaker,
    StartSpeaker,
    Play,
    Inspect,
    LockUi,
    Begin,
    Configure,
    Allocate,
    Restore,
    Reject,
    Clear,
    Commit,
    UnlockUi,
    PushBlank,
    Inputs,
    Clock,
    Compare,
    Acquire,
    Signature,
    Remember,
    Layout,
    Present,
    Capture,
    Sleep,
    Wake,
    Rebase,
    Button,
    Workspace,
    Release,
    Speaker,
    Abort,
}

enum Fault {
    Rotation,
    Storage,
    Canvas,
}

#[repr(C)]
struct Failure {
    stage: *const core::ffi::c_char,
    detail: *const core::ffi::c_char,
}

#[inline(never)]
fn abort(service: Service, turn: &mut Exchange, fault: Fault) {
    let (stage, detail, count_error) = match fault {
        Fault::Rotation => (
            c"display_rotation_init_failed",
            c"rotation dimensions did not match CoreS3 panel",
            false,
        ),
        Fault::Storage => (
            c"display_model_create_failed",
            c"display state allocation failed",
            false,
        ),
        Fault::Canvas => (
            c"display_canvas_create_failed",
            c"display sprite allocation failed",
            true,
        ),
    };
    let mut failure = Failure {
        stage: stage.as_ptr(),
        detail: detail.as_ptr(),
    };
    if count_error {
        locked(|state| state.counters.canvas_error());
    }
    turn.operation = Operation::Abort;
    // No workspace remains live. Lend the diagnostic only
    // for the final service call, which deletes this worker on target.
    invoke(service, core::ptr::from_mut(&mut failure).cast(), turn);
}

#[derive(Default)]
#[repr(C)]
struct Exchange {
    input: Input,
    signature: u64,
    utc: i64,
    generation: u32,
    operation: Operation,
    result: bool,
    unchanged: bool,
    acquired: bool,
    speaker_value: u8,
    audio: sound::Audio,
    orientation: orientation::Turn,
    update: *mut canvas::update::Update<'static>,
    update_record: *mut crate::ota::DisplayRecord,
}

const _: () = assert!(
    size_of::<Exchange>()
        == if cfg!(target_pointer_width = "32") {
            144
        } else {
            152
        }
        && core::mem::offset_of!(Exchange, orientation) == 120
        && core::mem::offset_of!(Exchange, operation) == 60
);

callback!(invoke, Service, (turn: &mut Exchange) -> Context);

// One immutable port, pinned to the linked M5 adapter. Open reports
// geometry without a workspace. Workspace hands ownership to this task.
#[repr(C)]
pub struct Driver {
    service: Service,
}

struct Panel<'a> {
    workspace: NonNull<core::ffi::c_void>,
    service: Service,
    turn: &'a mut Exchange,
}

impl<'a> Panel<'a> {
    #[inline(never)]
    fn open(service: Service, turn: &'a mut Exchange) -> Option<Self> {
        use Operation::*;
        turn.audio.volume = settings::sound().0;
        turn.orientation.prepare();
        turn.operation = Open;
        invoke(service, core::ptr::null_mut(), turn);
        if !turn.orientation.opened() {
            abort(service, turn, Fault::Rotation);
            return None;
        }
        turn.operation = Workspace;
        let Some(workspace) = NonNull::new(invoke(service, core::ptr::null_mut(), turn)) else {
            abort(service, turn, Fault::Storage);
            return None;
        };
        let mut panel = Self {
            workspace,
            service,
            turn,
        };
        panel.perform(Allocate)?;
        if !panel.turn.result {
            // The workspace has a constructed canvas but no sprite. Consume
            // the workspace before reporting failure or deleting the task.
            panel.turn.operation = Release;
            invoke(service, workspace.as_ptr(), panel.turn);
            abort(service, panel.turn, Fault::Canvas);
            return None;
        }
        panel.perform(Speaker)?;
        panel.turn.audio.ready = panel.turn.result;
        handoff::presented(true);
        capture_adapter::activate();
        panel.turn.input.awake = true;
        panel.perform(Rebase)?;
        if panel.turn.audio.ready {
            panel.turn.speaker_value = panel.turn.audio.volume;
            panel.perform(Volume)?;
        }
        Some(panel)
    }

    fn sound(&mut self, speaker: &mut sound::Speaker) -> Option<()> {
        use Operation::*;
        if !self.turn.audio.ready {
            return Some(());
        }
        self.perform(SoundSample)?;
        self.turn.audio.playing = if self.turn.audio.active {
            self.perform(Playing)?;
            self.turn.result
        } else {
            false
        };
        let plan = speaker.plan(&mut self.turn.audio);
        if plan.adjust {
            self.turn.speaker_value = self.turn.audio.volume;
            self.perform(Volume)?;
        }
        if plan.stop {
            self.perform(StopSpeaker)?;
            self.turn.audio.active = false;
        }
        if plan.cue != sound::Cue::None {
            if !self.turn.audio.active {
                self.perform(StartSpeaker)?;
                if !self.turn.result {
                    // A failed begin can leave the amp or I2S partially configured.
                    return self.perform(StopSpeaker);
                }
                self.turn.audio.active = true;
            }
            self.turn.speaker_value = plan.cue as u8;
            self.perform(Play)?;
        }
        Some(())
    }

    fn refresh_update(&mut self) {
        // SAFETY: Inputs provides separate, aligned PSRAM slots for the
        // detached record and the display update. The first field of
        // repr(C) Update is the status output. Its canvas is initialized
        // by the driver. Expose the pair only after a successful write.
        let valid = unsafe {
            let out = self
                .turn
                .update
                .cast::<core::mem::MaybeUninit<crate::snapshots::UploadStatus>>();
            match (out.as_mut(), self.turn.update_record.as_mut()) {
                (Some(status), Some(record)) => crate::ota::display_status(status, record),
                _ => false,
            }
        };
        if !valid {
            self.turn.update = core::ptr::null_mut();
        }
    }

    // The port lends this task-private PSRAM slot until the next
    // refresh. End the borrow before every driver operation.
    fn update(&mut self) -> Option<&mut canvas::update::Update<'static>> {
        // SAFETY: null denotes no OTA snapshot. Otherwise this slot belongs
        // to the display workspace and contains a detached status and canvas.
        unsafe { self.turn.update.as_mut() }
    }

    // A failed acquisition must leave the panel asleep. Only a fully
    // composed layout or overlay reaches this point.
    fn present(&mut self) -> Option<(u64, u64)> {
        let rendered = clock();
        if !self.turn.input.awake {
            self.perform(Operation::Wake)?;
            handoff::presented(true);
            locked(|state| presentation::wake(&mut state.counters, clock()));
            self.turn.input.awake = true;
        }
        self.perform(Operation::Present)?;
        Some((rendered, clock()))
    }

    fn perform(&mut self, operation: Operation) -> Option<()> {
        self.turn.operation = operation;
        let ptr = self.workspace.as_ptr();
        (invoke(self.service, ptr, self.turn) == ptr).then_some(())
    }
}

#[derive(Default)]
struct Owner {
    display: Display,
    schedule: Schedule,
    speaker: sound::Speaker,
    signature: u64,
}

impl Owner {
    // Calendar conversion and power accounting finish before painting.
    // Keep their scratch out of the frame retained across the OTA read.
    #[inline(never)]
    fn power(&mut self, panel: &mut Panel<'_>) -> Option<Plan> {
        let mut plan = coffee_display_plan(&mut self.display, &panel.turn.input);
        if plan.reason == Reason::Idle {
            let sleep = settings::sleep();
            if sleep.enabled && sleep.scheduled {
                panel.perform(Operation::Clock)?;
            }
            if !allows_sleep(&mut self.schedule, &sleep, panel.turn.utc) {
                plan.reason = Reason::KeptAwake;
            }
        }
        locked(|state| presentation::plan(&mut state.counters, plan.reason, plan.manual));
        Some(plan)
    }

    fn cycle(&mut self, panel: &mut Panel<'_>) -> Option<()> {
        use Operation::*;
        panel.perform(Delay)?;
        let started = clock();
        locked(|state| state.begin(started));
        panel.perform(Refresh)?;
        panel.sound(&mut self.speaker)?;
        if panel.orient()? {
            coffee_display_applied(&mut self.display, ROTATED, 0, false);
            return Some(());
        }
        presentation_adapter::inputs(&mut panel.turn.input);
        panel.perform(Inputs)?;
        panel.refresh_update();
        if !panel.turn.orientation.touch {
            panel.perform(Button)?;
        }
        panel.turn.input.button |= super::handoff::take_button();
        let overlay = panel.update().and_then(|u| u.view());
        panel.turn.input.overlay = overlay.is_some();
        let plan = self.power(panel)?;
        if plan.reason == Reason::Idle {
            if panel.turn.input.awake {
                panel.perform(Sleep)?;
                handoff::presented(false);
                locked(|state| {
                    presentation::sleep(&mut state.counters, &panel.turn.input, clock())
                });
                panel.turn.input.awake = false;
            }
            locked(|state| state.counters.skip(true));
            return panel.perform(Capture);
        }

        if plan.draw == Draw::IfChanged {
            panel.perform(Compare)?;
            if panel.turn.unchanged {
                locked(|state| state.counters.skip(false));
                return panel.perform(Capture);
            }
        }
        let presented;
        if plan.draw == Draw::Overlay {
            let installing = panel.update()?.paint(overlay?);
            presented = Some(panel.present()?);
            coffee_display_applied(&mut self.display, OVERLAY, 0, false);
            if installing {
                panel.update()?.presented();
            }
        } else {
            panel.perform(Acquire)?;
            if !panel.turn.acquired {
                return panel.perform(Capture);
            }
            panel.perform(Signature)?;
            let unchanged = plan.draw != Draw::Redraw && self.signature == panel.turn.signature;
            if !unchanged {
                panel.turn.input.stale =
                    locked(|state| coffee_display_ui_stale(state.ui.available));
                panel.perform(Layout)?;
            }
            panel.perform(Remember)?;
            presented = if unchanged {
                locked(|state| state.counters.skip(false));
                None
            } else {
                Some(panel.present()?)
            };
            self.signature = panel.turn.signature;
            coffee_display_applied(
                &mut self.display,
                LAYOUT,
                panel.turn.generation,
                panel.turn.input.stale,
            );
        }
        if let Some((rendered, finished)) = presented {
            if locked(|state| state.finish(rendered, finished)) {
                panel.perform(Rebase)?;
            }
            capture_adapter::present(finished);
        }
        panel.perform(Capture)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_display_task(driver: &Driver) {
    let mut turn = Exchange::default();
    if let Some(mut panel) = Panel::open(driver.service, &mut turn) {
        let mut owner = Owner::default();
        while owner.cycle(&mut panel).is_some() {}
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_test_rotation(workspace: NonNull<core::ffi::c_void>, driver: &Driver) -> bool {
    Panel {
        workspace,
        service: driver.service,
        turn: &mut Exchange::default(),
    }
    .orient()
        == Some(true)
}

// Exercise the same driver calls across a sequence of detached observations.
#[cfg(not(target_arch = "xtensa"))]
#[repr(C)]
struct HostAudio {
    initialized: u64,
    speaker: core::mem::MaybeUninit<sound::Speaker>,
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_test_audio(
    state: &mut HostAudio,
    workspace: NonNull<core::ffi::c_void>,
    driver: &Driver,
    turn: &mut Exchange,
    volume: u8,
) -> bool {
    const _: () = assert!(size_of::<HostAudio>() <= 40 && align_of::<HostAudio>() <= 8);
    if state.initialized == 0 {
        state.speaker.write(sound::Speaker::default());
        state.initialized = 1;
        turn.audio.ready = true;
        turn.audio.volume = volume;
    }
    let mut panel = Panel {
        workspace,
        service: driver.service,
        turn,
    };
    // SAFETY: the harness retains this initialized, exclusive slot between calls.
    panel
        .sound(unsafe { state.speaker.assume_init_mut() })
        .is_some()
        && panel.turn.audio.active
}
