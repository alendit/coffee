//! Host replay of the production scale publication owner.

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_scale_publish(
    sample: &super::Snapshot,
    out: &mut core::mem::MaybeUninit<super::Snapshot>,
) {
    out.write(super::publication::publish(sample));
}

// Replay detached observations at each receipt boundary on the host.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_scale_observe_tare(
    sample: &super::Snapshot,
    now_us: u64,
    out: &mut core::mem::MaybeUninit<super::Event>,
) -> bool {
    let Some(event) = super::publication::observe_tare(sample, now_us) else {
        return false;
    };
    out.write(event);
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_scale_tare_reply(
    link: &crate::snapshots::RadioLink,
    out: &mut core::mem::MaybeUninit<super::Event>,
) -> bool {
    let Some(event) = super::lifecycle_adapter::tare_reply(link) else {
        return false;
    };
    out.write(event);
    true
}
