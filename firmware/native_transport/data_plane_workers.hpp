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

// The task consumes the allocation once. The two capacities are
// checked against the Rust views before any slot is borrowed.
struct StorageDriver {
    uint32_t bytes, query;
    void *context;
};
extern "C" void coffee_storage_task(void *driver);
#ifndef ESP_PLATFORM
extern "C" bool coffee_storage_test_drain(void *, bool);
extern "C" bool coffee_storage_test_query(void *);
extern "C" bool coffee_storage_test_loss(void *);
#endif
