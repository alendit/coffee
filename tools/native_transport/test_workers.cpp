#include "data_plane_workers.hpp"
#include <cassert>
#include <cstdlib>

using Work = StorageOperation;
struct Disk {
    uint64_t now;
    unsigned turn, attempts, queries, reads, fits;
    bool opened, fit, blocked;
    bool sampled, waited;
    uint64_t retry;
};

static bool perform(void *opaque, StorageTurn *result) {
    auto &disk = *static_cast<Disk *>(opaque);
    auto &r = *result;
    switch (r.op) {
        case Work::Initial:
            assert(!disk.attempts && !disk.turn);
            ++disk.attempts;
            r.mounted = false;
            r.now = 0;
            break;
        case Work::Deferred:
            r.done = disk.turn == 4;
            break;
        case Work::Capture:
            if (disk.turn == 2) {
                r.done = true;
                assert(++disk.reads <= 4);
            }
            break;
        case Work::Ota: {
            const uint64_t times[] = {4999999,5000000,10000000,10001000,10001999,
                                      10002000,11001999,11002000,11002001};
            r.now = disk.now = times[disk.turn];
            break;
        }
        case Work::Mount:
            assert(disk.turn == 1 || disk.turn == 3);
            r.mounted = ++disk.attempts == 3;
            r.now += 1000;
            disk.retry = 10002000;
            break;
        case Work::Flush:
            assert(disk.turn == 5 || disk.turn == 7);
            break;
        case Work::Database:
            assert(disk.turn == 5);
            disk.opened = true;
            break;
        case Work::Event:
            assert(disk.opened);
            if (disk.turn == 6) {
                // A second close must wait for the pending thermal fit.
                if (disk.fit) {
                    r.waiting_close = true;
                    disk.blocked = true;
                } else {
                    disk.fit = true;
                    r.done = true;
                }
            }
            break;
        case Work::Loss:
            r.fit = disk.fit;
            r.queued = disk.blocked;
            break;
        case Work::Fit:
            assert(disk.blocked && disk.turn == 6);
            ++disk.fits;
            disk.fit = disk.blocked = false;
            r.done = true;
            break;
        case Work::Query:
            assert(disk.turn >= 7 && disk.fits == 1);
            ++disk.queries;
            break;
        case Work::Sample:
            assert(!disk.sampled);
            disk.sampled = true;
            break;
        case Work::Wait:
            assert(!disk.waited);
            disk.waited = true;
            break;
        case Work::Debug:
            assert(disk.opened && disk.turn >= 6);
            break;
        case Work::Log:
            assert(disk.turn != 4);
            break;
        case Work::History: break;
    }
    const bool sleep = disk.turn != 2 && disk.turn != 6;
    if (r.op == Work::Wait || (r.op == Work::Sample && !sleep) ||
        (r.op == Work::Ota && disk.turn == 2)) {
        assert(disk.waited == sleep);
        assert(disk.sampled == (disk.turn == 1 || disk.turn == 3 ||
            disk.turn == 5 || disk.turn == 6 || disk.turn == 7));
        disk.sampled = disk.waited = false;
        if (++disk.turn == 9) return false;
    }
    r.database_retry = disk.retry;
    r.ready = disk.opened;
    return true;
}

static void storage_schedule() {
    Disk disk = {};
    StorageDriver driver = {perform, &disk};
    coffee_storage_task(&driver);
    assert(!driver.context && disk.turn == 9 && disk.attempts == 3);
    assert(disk.reads == 4 && disk.fits == 1 && disk.queries == 2);
    // A second entry cannot claim the original workspace.
    coffee_storage_task(&driver);
    assert(disk.turn == 9);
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
        turn.rise = 1000;
        turn.now = 2000 + cycle;
        break;
    case Phase::Receive:
        assert(step++ == 2);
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
