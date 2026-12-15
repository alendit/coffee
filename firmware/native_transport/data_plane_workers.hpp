#pragma once
#include <stdint.h>

// The telemetry task takes the startup allocation exactly once.
struct TelemetryDriver {
    void *context;
#ifndef ESP_PLATFORM
    void (*service)(void *);
#endif
    uint64_t chord_us;
};
enum class TelemetryPhase : uint8_t {
    Initialize, Snapshot, Receive, Qualify, Reconcile, Publish
};
struct TelemetryTurn {
    uint64_t now, rise;
    void *context;
    uint32_t wait_ms;
    TelemetryPhase phase;
    bool drained;
};
extern "C" void coffee_telemetry_task(void *driver);

// Only the storage task owns this state. SQLite, FAT and queue payloads
// remain in the adapter and never cross the scheduling boundary.
class StorageOwner {
    [[maybe_unused]] uint64_t storage[4] = {};
public:
    StorageOwner() = default;
    StorageOwner(const StorageOwner &) = delete;
    StorageOwner &operator=(const StorageOwner &) = delete;
};
enum class StorageWork : uint8_t {
    Start, Capture, Shots, Debug, Log, History, Ota, Flush, Mount, Database, Finish
};
struct StorageReceipt {
    uint64_t clock, database_retry;
    uint8_t work;
    bool mounted, database_ready;
};
struct StorageCommand {
    StorageWork work;
    bool mounted, sample, sleep;
};
extern "C" StorageCommand coffee_storage_next(StorageOwner *, const StorageReceipt *);
