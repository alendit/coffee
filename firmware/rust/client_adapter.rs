//! Synchronous copies of machine identity, never references to VM objects.
use crate::{
    client::{self, Id},
    snapshots::ClientView,
};

#[unsafe(no_mangle)]
extern "C" fn coffee_client_begin(active: &ClientView, id: &Id, profile: &Id) -> u8 {
    client::begin(active, id, profile)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_client_next(op: u8, receipt: u32) -> u8 {
    client::next(op, receipt)
}
