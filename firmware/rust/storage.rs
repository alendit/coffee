//! The storage task owns the media lease and database workspace from startup.
//! Each call borrows them synchronously for one bounded operation. The native
//! side never decides which queue, retry or maintenance step runs next.
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod admission;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod card_adapter;
mod corrections;
mod corrections_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod status_adapter;
pub(crate) use corrections::Corrections;
pub(crate) use corrections_adapter::held as with_corrections_locked;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod database;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod debug;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod delivery;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod delivery_adapter;
mod events;
#[cfg(any(
    target_arch = "xtensa",
    feature = "logs-host",
    feature = "delivery-host"
))]
mod failure_adapter;
#[cfg(any(
    target_arch = "xtensa",
    feature = "logs-host",
    feature = "delivery-host"
))]
mod failures;
#[cfg(any(target_arch = "xtensa", feature = "logs-host"))]
mod file_adapter;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod fit;
#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
mod fit_adapter;
#[cfg(any(
    target_arch = "xtensa",
    feature = "logs-host",
    feature = "delivery-host",
    feature = "update-host",
    feature = "pump-host"
))]
pub(crate) mod health;
#[cfg(any(
    target_arch = "xtensa",
    feature = "logs-host",
    feature = "delivery-host",
    feature = "update-host",
    feature = "pump-host"
))]
mod health_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) use health_adapter::bind_locked;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod history;
mod json;
#[cfg(not(target_arch = "xtensa"))]
mod json_adapter;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod learning;
#[cfg(any(target_arch = "xtensa", feature = "logs-host"))]
mod log_adapter;
#[cfg(any(target_arch = "xtensa", feature = "logs-host"))]
pub(crate) mod logs;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod media;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod queries;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod query;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod recipes;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod request;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod request_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod resource_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) mod resources;
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
mod restore;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod schema;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
mod sqlite_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod task;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
mod worker_adapter;
