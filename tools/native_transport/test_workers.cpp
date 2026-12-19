#include "data_plane_workers.hpp"
#include <cassert>
#include <cstdlib>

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
    TelemetryDriver driver{&cycle, telemetry, 1000};
    coffee_telemetry_task(&driver);
    return 1;
}
