#include "data_plane_workers.hpp"
#include <cassert>
#include <cstdlib>

static void storage_schedule() {
    using Work = StorageWork;
    StorageOwner owner;
    StorageReceipt result = {};
    auto next = [&](Work expected, uint8_t previous = 0) {
        result.work = previous;
        const auto cmd = coffee_storage_next(&owner, &result);
        assert(cmd.work == expected);
        return cmd;
    };
    auto batch = [&](uint64_t time, bool mounted, bool record = false) {
        assert(next(Work::Capture).mounted == mounted);
        next(Work::Shots, record ? 1 : 0);
        if (mounted) next(Work::Debug);
        next(Work::Log);
        next(Work::History);
        next(Work::Ota);
        result.clock = time;
    };
    batch(4999999, false);
    assert(next(Work::Finish).sleep);
    batch(5000000, false);
    next(Work::Mount);
    result.clock += 1000;  // failed mount, elapsed I/O counts towards next retry
    assert(next(Work::Finish).sample);
    batch(10000000, false, true);
    assert(!next(Work::Finish).sleep);
    batch(10001000, false);
    next(Work::Mount);
    result.mounted = true;
    result.database_retry = 10002000;
    assert(next(Work::Finish).mounted);
    batch(10001999, true);
    next(Work::Flush);
    assert(!next(Work::Finish).sample);  // deferred, retry immediately
    batch(10002000, true);
    next(Work::Flush);
    next(Work::Database, 2);
    result.database_ready = true;
    assert(next(Work::Finish).sample);
    batch(11001999, true);
    assert(next(Work::Finish).sleep);
    batch(11002000, true);
    next(Work::Flush);
    assert(next(Work::Finish, 2).sample);
}

static unsigned cycle, step;
static void telemetry(void *arg) {
    auto &turn = *static_cast<TelemetryTurn *>(arg);
    using Phase = TelemetryPhase;
    assert(turn.context == &cycle);
    switch (turn.phase) {
    case Phase::Initialize:
        assert(!step && !cycle);
        step = 1;
        break;
    case Phase::Snapshot:
        assert(step++ == 1);
        turn.ack = cycle == 2 ? 8 : 7;
        turn.rise = 1000;
        turn.now = 2000 + cycle;
        break;
    case Phase::Receive:
        assert(step++ == 2);
        assert(turn.ack == (cycle == 0 ? 7u : cycle == 1 ? 0u : 8u));
        assert(turn.wait_ms == (cycle == 0 ? 1u : 0u));
        turn.drained = cycle != 0;
        break;
    case Phase::Qualify:
        assert(cycle && step++ == 3);
        break;
    case Phase::Reconcile:
        assert(step == (cycle ? 4u : 3u));
        step = 5;
        break;
    case Phase::Publish:
        assert(step == 5);
        if (++cycle == 3) std::exit(0);
        step = 1;
        break;
    }
}

int main() {
    storage_schedule();
    TelemetryDriver driver{&cycle, telemetry, 1000};
    coffee_telemetry_task(&driver);
    return 1;
}
