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

// The driver hands off a single-use allocation. Each operation borrows
// the workspace synchronously and returns an updated database receipt.
enum class StorageOperation : uint8_t {
    Initial, Deferred, Capture, Event, Loss, Fit, Query, Debug,
    Log, History, Ota, Flush, Mount, Database, Sample, Wait,
};
struct StorageTurn {
    uint64_t now, database_retry;
    StorageOperation op;
    bool mounted, ready, fit, waiting_close, queued, done;
};
using StorageService = bool (*)(void *, StorageTurn *);
struct StorageDriver {
    StorageService service;
    void *context;
};
extern "C" void coffee_storage_task(void *driver);
#ifndef ESP_PLATFORM
extern "C" bool coffee_storage_test_drain(StorageService, void *, bool, bool);
#endif
