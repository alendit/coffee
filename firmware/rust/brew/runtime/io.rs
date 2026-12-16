//! Synchronous board boundary. Snapshot writers finish before returning.
//! No operation can retain a borrow or call the task recursively.
use super::*;
use core::{
    cell::UnsafeCell,
    ffi::c_void,
    ptr::NonNull,
    sync::atomic::{AtomicBool, Ordering},
};

#[derive(Default)]
#[repr(C)]
pub(super) struct Events {
    pub rise: u64,
    pub next: u32,
    pub newest: u32,
    pub valid: bool,
    pub lost: bool,
    pub gap: bool,
    pub button: u8,
}

type Session = [u8; 64];
type Shot = [u8; 33];

unsafe extern "C" {
    #[link_name = "coffee_brew_tick"]
    pub(super) safe fn now() -> u64;
    #[link_name = "coffee_brew_runtime_epoch"]
    pub(super) safe fn epoch() -> u32;
    #[link_name = "coffee_brew_publish"]
    safe fn publish_snapshot(status: &Status, done: bool);
    #[link_name = "coffee_brew_identity_arm"]
    pub(super) safe fn arm(command: &Command) -> bool;
    #[link_name = "coffee_brew_identity_disarm"]
    pub(super) safe fn disarm();
    #[link_name = "coffee_brew_read_events"]
    pub(super) safe fn read_events(cursor: u32, dest: &mut Events) -> bool;
    #[link_name = "coffee_brew_reset_baseline"]
    pub(super) safe fn reset_baseline();
    fn coffee_brew_take_command() -> *const Command;
    fn coffee_brew_take(uptime: &mut u32) -> *mut c_void;
    fn coffee_brew_wait(uptime: &mut u32) -> bool;
    #[link_name = "coffee_uart_brew_claim"]
    pub(super) safe fn claim(session: &Session, owner: u32, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_program"]
    pub(super) safe fn program(
        session: &Session,
        owner: u32,
        epoch: u32,
        origin: u64,
        period: u32,
        on: u32,
    ) -> bool;
    #[link_name = "coffee_uart_brew_renew"]
    pub(super) safe fn renew(session: &Session, owner: u32, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_release"]
    pub(super) safe fn release(session: &Session, owner: u32);
    #[link_name = "coffee_uart_brew_button_claim"]
    pub(super) safe fn button_claim(session: &Session, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_button_suppress"]
    pub(super) safe fn button_suppress(session: &Session, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_button_renew"]
    pub(super) safe fn button_renew(session: &Session, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_button_release"]
    pub(super) safe fn button_release(session: &Session);
    #[link_name = "coffee_uart_brew_output_claim"]
    pub(super) safe fn output_claim(session: &Session, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_output_program"]
    pub(super) safe fn output_program(
        session: &Session,
        epoch: u32,
        pump: bool,
        valve: bool,
    ) -> bool;
    #[link_name = "coffee_uart_brew_output_renew"]
    pub(super) safe fn output_renew(session: &Session, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_output_release"]
    pub(super) safe fn output_release(session: &Session);
    #[link_name = "coffee_uart_brew_cleaning_handoff"]
    pub(super) safe fn cleaning_handoff(session: &Session, epoch: u32) -> bool;
    #[link_name = "coffee_uart_brew_session_valid"]
    pub(super) safe fn session_valid(session: &Session) -> bool;
    #[link_name = "coffee_uart_brew_session_renew"]
    pub(super) safe fn session_renew(session: &Session, epoch: u32) -> bool;
    #[link_name = "coffee_data_plane_stop_input_snapshot"]
    pub(super) safe fn stop_input_snapshot(generation: u32, dest: &mut StopInput) -> bool;
    #[link_name = "coffee_ble_output_stop_snapshot"]
    pub(super) safe fn ble_output_stop_snapshot(dest: &mut Scale) -> bool;
    #[link_name = "coffee_data_plane_brew_runtime_snapshot"]
    pub(super) safe fn brew_runtime_snapshot(dest: &mut Snapshot) -> bool;
    #[link_name = "coffee_data_plane_brew_request_snapshot"]
    pub(super) safe fn brew_request_snapshot(dest: &mut Request);
    #[link_name = "coffee_data_plane_brew_input"]
    pub(super) safe fn brew_input(dest: &mut Signals) -> bool;
    #[link_name = "coffee_data_plane_brew_flush_override"]
    pub(super) safe fn brew_flush_override(active: bool) -> bool;
    #[link_name = "coffee_data_plane_brew_lifecycle"]
    pub(super) safe fn brew_lifecycle(
        kind: u8,
        at: u64,
        status: u8,
        close: u8,
        reason: Option<&[u8; 64]>,
    ) -> bool;
    #[link_name = "coffee_data_plane_control_owner_wake"]
    pub(super) safe fn control_owner_wake();
    #[link_name = "coffee_data_plane_pump_strength_auto_stop_admit"]
    pub(super) safe fn pump_strength_auto_stop_admit(
        shot: &Shot,
        owner: u32,
        generation: u32,
        epoch: u32,
        at: u64,
    ) -> bool;
    #[link_name = "coffee_data_plane_pump_strength_auto_stop_cancel"]
    pub(super) safe fn pump_strength_auto_stop_cancel(
        shot: &Shot,
        owner: u32,
        generation: u32,
        epoch: u32,
    ) -> bool;
    #[cfg(not(any(target_arch = "xtensa", feature = "pump-host")))]
    fn coffee_data_plane_brew_pump_decision_step(
        scratch: *mut c_void,
        input: &Snapshot,
        out: &mut PumpDecision,
    ) -> bool;
}

pub(super) fn brew_pump_decision_step<'a>(
    scratch: &'a mut Scratch,
    input: &Snapshot,
) -> Option<&'a PumpDecision> {
    #[cfg(not(any(target_arch = "xtensa", feature = "pump-host")))]
    {
        scratch.simulated = PumpDecision::EMPTY;
        let ok = unsafe {
            coffee_data_plane_brew_pump_decision_step(
                scratch.workspace.as_ptr().cast(),
                input,
                &mut scratch.simulated,
            )
        };
        ok.then_some(&scratch.simulated)
    }
    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    super::super::owner::step(scratch, input)
}

pub(super) struct Pending(NonNull<Command>);
impl core::ops::Deref for Pending {
    type Target = Command;
    fn deref(&self) -> &Command {
        // The atomic slot is owned by the task until completion. A
        // management timeout never takes it back.
        unsafe { self.0.as_ref() }
    }
}

impl Pending {
    pub(super) fn complete(self, status: &Status) {
        // The producer may reuse this slot immediately after publication.
        publish_snapshot(status, true);
    }
}

pub(super) fn publish(status: &Status) {
    publish_snapshot(status, false);
}

pub(super) fn take_command() -> Option<Pending> {
    NonNull::new(unsafe { coffee_brew_take_command() }.cast_mut()).map(Pending)
}

#[cfg(feature = "brew-host")]
unsafe extern "C" {
    fn test_pid_step(pid: &mut Pid, config: &Config, input: &Input, out: &mut Output) -> i32;
    fn test_pid_reset(pid: &mut Pid);
}

pub(super) fn pid_step(pid: &mut Pid, config: &Config, input: &Input, out: &mut Output) -> i32 {
    #[cfg(feature = "brew-host")]
    unsafe {
        test_pid_step(pid, config, input, out)
    }
    #[cfg(not(feature = "brew-host"))]
    match pid.step(config, input) {
        Ok(value) => {
            *out = value;
            0
        }
        Err(code) => code,
    }
}

pub(super) fn reset(pid: &mut Pid) {
    #[cfg(feature = "brew-host")]
    unsafe {
        test_pid_reset(pid)
    }
    #[cfg(not(feature = "brew-host"))]
    {
        *pid = Pid::EMPTY;
    }
}

struct Task {
    runtime: Runtime,
    work: Work,
}

impl Task {
    const NEW: Self = Self {
        runtime: Runtime::EMPTY,
        work: Work {
            input: Snapshot::EMPTY,
            stop: StopInput::EMPTY,
        },
    };
}

struct Slot(UnsafeCell<Task>);
// The sole entry checks out the storage once, before the first turn.
// The embedded worker never releases it or exports a pointer to it.
unsafe impl Sync for Slot {}
static ACTIVE: AtomicBool = AtomicBool::new(false);
static TASK: Slot = Slot(UnsafeCell::new(Task::NEW));

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_task(_: *mut c_void) {
    if ACTIVE.swap(true, Ordering::Acquire) {
        return;
    }
    let task = unsafe { &mut *TASK.0.get() };
    let mut wake = 0;
    let Some(token) = NonNull::new(unsafe { coffee_brew_take(&mut wake) }) else {
        return;
    };
    let mut scratch = Scratch {
        workspace: token.cast(),
        #[cfg(not(any(target_arch = "xtensa", feature = "pump-host")))]
        simulated: PumpDecision::EMPTY,
    };
    #[cfg(target_arch = "xtensa")]
    unsafe { scratch.workspace.as_mut() }.initialize();
    #[cfg(target_arch = "xtensa")]
    task.runtime.initialize("awaiting_configuration");
    loop {
        task.runtime.turn(&mut task.work, &mut scratch);
        if !unsafe { coffee_brew_wait(&mut wake) } {
            break;
        }
    }
    #[cfg(feature = "brew-host")]
    ACTIVE.store(false, Ordering::Release);
}

#[cfg(feature = "brew-host")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_brew_host_reset() {
    // Host fixture calls are serialized, between individual task turns.
    let task = unsafe { &mut *TASK.0.get() };
    // The reference fixture resets the session but keeps configured steam gains.
    let gains = task.runtime.steam_config;
    *task = Task::NEW;
    task.runtime.steam_config = gains;
    task.runtime.initialize("host_test_stock");
    publish(&task.runtime.status);
    reset(&mut task.runtime.pid);
}

#[cfg(feature = "brew-host")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_brew_host_model() -> *mut Model {
    // The fixture only borrows a model between turns. Never cache this
    // pointer across Rust's next exclusive borrow of the task.
    unsafe { &raw mut (*TASK.0.get()).runtime.thermal_model }
}

#[cfg(feature = "brew-host")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_brew_host_projections() -> u32 {
    unsafe { (*TASK.0.get()).runtime.thermal_projection_calculations }
}
