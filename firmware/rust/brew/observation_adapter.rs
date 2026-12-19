//! Locked calls from the data plane. The epoch hint remains a separate
//! atomic so a reader can test it without touching the publication.
use super::observations::Observations;
use crate::{
    pressure::Status as Pressure,
    snapshots::{
        Changes, DriveRun, DriveStop, DriveTelemetry, Live, Signals, Snapshot, Sound, StopInput,
        StopRun, StopSample,
    },
};
use core::mem::MaybeUninit;

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_input(
    owner: &mut Observations,
    input: Option<&Signals>,
    powered_at_us: u64,
) {
    if let Some(input) = input {
        owner.input = *input;
        owner.powered_at_us = powered_at_us;
    } else {
        owner.reset_input();
    }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_signals(owner: &Observations, out: &mut MaybeUninit<Signals>) {
    out.write(owner.signals());
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_sound(owner: &Observations, live: &Live, out: &mut Sound) {
    *out = owner.sound(live);
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_projection(owner: &Observations, live: &Live, view: &mut Snapshot) {
    view.input = owner.input;
    view.machine_powered_at_us = owner.powered_at_us;
    view.shot_live = *live;
    view.pump_measurements = owner.pump;
    view.stop_input_run_generation = owner.cache.run_generation;
    view.stop_input_lifecycle_epoch = owner.cache.lifecycle_epoch;
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_drive(owner: &Observations, run: &mut DriveRun) {
    run.generation = owner.cache.run_generation;
    run.epoch = owner.cache.lifecycle_epoch;
    run.active = owner.cache.run_active;
    run.timer = owner.input.timer_state;
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_live(
    owner: &mut Observations,
    previous: &mut Live,
    input: &Signals,
    live: &Live,
    at: u64,
    pressure: &Pressure,
    scale: &StopSample,
    stopped: bool,
    stop: &DriveStop,
    complete: bool,
    changes: &mut Changes,
) {
    *changes = owner.publish(
        previous, input, live, at, pressure, scale, stopped, stop, complete,
    );
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_begin(
    owner: &mut Observations,
    generation: u32,
    at: u64,
    cutoff: u32,
) -> u32 {
    owner.cache.begin(generation, at, cutoff)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_invalidate(owner: &mut Observations, generation: u32) -> u32 {
    owner.cache.invalidate(generation)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_run(owner: &Observations, out: &mut StopRun) {
    *out = owner.cache.run();
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_prepare(
    out: &mut MaybeUninit<StopInput>,
    run: &StopRun,
    input: &Signals,
    live: &Live,
    target: &DriveTelemetry,
    scale: &StopSample,
) -> bool {
    // All fields are fixed arrays of numbers. Initialize directly in the
    // telemetry workspace, including padding and absent optional samples.
    let sample = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    sample.prepare(run, input, live, target, scale)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_publish(
    owner: &mut Observations,
    prepared: Option<&mut StopInput>,
    generation: u32,
    epoch: u32,
    sampled: u64,
    changes: &mut Changes,
) {
    if let Some(prepared) = prepared {
        owner
            .cache
            .publish(prepared, generation, epoch, sampled, changes);
    }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_stop(
    owner: &Observations,
    generation: u32,
    out: Option<&mut MaybeUninit<StopInput>>,
) -> bool {
    let (Some(row), Some(out)) = (owner.cache.read(generation), out) else {
        return false;
    };
    out.write(*row);
    true
}

#[unsafe(no_mangle)]
extern "C" fn coffee_observe_flow(
    owner: &Observations,
    now: u64,
    flow: &mut MaybeUninit<i32>,
    received: &mut MaybeUninit<u64>,
) -> bool {
    let Some((value, at)) = owner.cache.flow(now) else {
        return false;
    };
    flow.write(value);
    received.write(at);
    true
}
