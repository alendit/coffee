//! The binding fences every operation with state_lock and provides
//! initialized fixed-size ID arrays. No Python object crosses this boundary.
use crate::client::{Client, Id};

#[unsafe(no_mangle)]
extern "C" fn coffee_client_begin(
    client: &mut Client,
    booted: bool,
    profile: &Id,
    id: &Id,
    expected: &Id,
) -> u8 {
    client.begin(booted, profile, id, expected)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_client_detach(client: &mut Client, booted: bool) -> u8 {
    client.detach(booted)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_client_next(client: &mut Client, op: u8, receipt: u32) -> u8 {
    client.next(op, receipt)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_client_present(client: &Client) -> bool {
    client.present()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_client_matches(client: &Client, id: &Id) -> bool {
    client.accepts(id)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_client_running(
    client: &Client,
    lifecycle: u8,
    committed: bool,
    stopping: bool,
    fault: u8,
) -> bool {
    client.running(lifecycle, committed, stopping, fault)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_client_snapshot(client: &Client, out: &mut Id) {
    client.snapshot(out)
}
