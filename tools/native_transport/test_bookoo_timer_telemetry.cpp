#include "bookoo_scale_timer.h"
#include "shot_recorder.h"

#include <cassert>
#include <cstdio>
#include <cstring>

static bool make_start(void *context, uint64_t at_us,
                       coffee_shot_start_t *start) {
    if (start == nullptr) return false;
    memset(start, 0, sizeof(*start));
    snprintf(start->id, sizeof(start->id), "timer-shot");
    snprintf(start->recipe_id, sizeof(start->recipe_id), "recipe");
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision), "fw");
    snprintf(start->profile_revision, sizeof(start->profile_revision), "profile");
    start->recipe_revision = 1;
    start->preinfusion_enabled = context != nullptr &&
        *static_cast<const bool *>(context);
    start->start_monotonic_us = at_us;
    return true;
}

static bool observe(coffee_bookoo_timer_phase_observer_t *observer,
        const coffee_shot_live_summary_t &live, bool preinfusion_enabled,
        bool cleaning_qualification_pending, uint64_t observed_at_us,
        uint32_t lifecycle_epoch, coffee_bookoo_timer_event_queue_t *handoff) {
    coffee_bookoo_timer_event_t event = {};
    const bool emitted = coffee_bookoo_timer_phase_observe(observer,
        live.phase == COFFEE_SHOT_LIVE_IDLE ? live.completed.shot_id :
            live.shot_id,
        lifecycle_epoch, live.phase == COFFEE_SHOT_LIVE_MACHINE,
        cleaning_qualification_pending, observed_at_us,
        live.phase == COFFEE_SHOT_LIVE_IDLE ? observer->shot_start_us :
            live.start_monotonic_us,
        preinfusion_enabled, live.preinfusion.failure_reason,
        live.preinfusion.has_normal_brew_start_us != 0,
        live.preinfusion.normal_brew_start_us, live.has_machine_end != 0 ||
            (live.phase == COFFEE_SHOT_LIVE_IDLE &&
             live.completed.machine_end_us != 0),
        live.phase == COFFEE_SHOT_LIVE_IDLE ? live.completed.machine_end_us :
            live.machine_end_us,
        false, &event);
    if (emitted) assert(coffee_bookoo_timer_event_queue_push(handoff, &event));
    return emitted;
}

static void test_timer_phase_composes_recorder_to_ble_handoff(void) {
    constexpr uint64_t shot_start_us = 100000;
    constexpr uint64_t qualification_us = 1100000;
    constexpr uint64_t machine_end_us = 1300000;
    bool preinfusion_enabled = false;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    coffee_bookoo_timer_phase_observer_t observer = {};
    coffee_bookoo_timer_event_queue_t handoff = {};
    coffee_bookoo_timer_event_t event = {};
    coffee_bookoo_timer_owner_t scale_timer = {};
    coffee_shot_live_summary_t live = {};
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    coffee_bookoo_timer_event_queue_init(&handoff);
    recorder.configure(nullptr, nullptr, make_start, &preinfusion_enabled);
    recorder.qualified_cycle(shot_start_us - 1000000, 90.0f, 0.0f, false);
    recorder.qualified_cycle(shot_start_us, 90.0f, 0.0f, true);
    recorder.live_summary(&live);
    assert(live.phase == COFFEE_SHOT_LIVE_MACHINE);
    assert(!observe(&observer, live, false, true,
        shot_start_us + 500000, 4, &handoff));
    assert(observe(&observer, live, false, false,
        qualification_us, 4, &handoff));
    assert(coffee_bookoo_timer_event_queue_pop(&handoff, &event));
    assert(event.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
           (event.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0 &&
           event.phase_at_us == qualification_us &&
           event.phase_boundary_us == shot_start_us &&
           event.lifecycle_epoch == 4 &&
           strcmp(event.shot_id, "timer-shot") == 0);
    assert(coffee_bookoo_timer_begin(&scale_timer, &event,
        shot_start_us - 1, 7, 1, address, qualification_us, 5000000));
    assert(coffee_bookoo_timer_start(&scale_timer, &event));
    assert(coffee_bookoo_timer_next_command(&scale_timer) ==
           COFFEE_BOOKOO_TIMER_COMMAND_RESET);
    assert(coffee_bookoo_timer_mark_submitted(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, qualification_us, 5000000));
    assert(coffee_bookoo_timer_complete(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 0, qualification_us + 1000));
    assert(coffee_bookoo_timer_next_command(&scale_timer) ==
           COFFEE_BOOKOO_TIMER_COMMAND_START);
    assert(coffee_bookoo_timer_mark_submitted(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_START, qualification_us + 1001, 5000000));
    assert(coffee_bookoo_timer_complete(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_START, 0, qualification_us + 2000));
    assert(!observe(&observer, live, false, false,
        qualification_us + 1000, 4, &handoff));

    recorder.qualified_cycle(machine_end_us, 90.0f, 0.0f, false);
    recorder.live_summary(&live);
    assert(live.phase == COFFEE_SHOT_LIVE_IDLE &&
           live.completed.available &&
           live.completed.machine_end_us == machine_end_us);
    assert(observe(&observer, live, false, false,
        machine_end_us, 4, &handoff));
    assert(coffee_bookoo_timer_event_queue_pop(&handoff, &event));
    assert(event.phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
           event.phase_at_us == machine_end_us &&
           event.phase_boundary_us == machine_end_us &&
           event.shot_start_us == shot_start_us);
    assert(coffee_bookoo_timer_end(&scale_timer, &event,
        machine_end_us, 5000000));
    assert(coffee_bookoo_timer_next_command(&scale_timer) ==
           COFFEE_BOOKOO_TIMER_COMMAND_STOP);
    assert(coffee_bookoo_timer_mark_submitted(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_STOP, machine_end_us + 1, 5000000));
    assert(coffee_bookoo_timer_complete(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_STOP, 0, machine_end_us + 1000));
    assert(!coffee_bookoo_timer_event_queue_pop(&handoff, &event));
}

static void test_preinfusion_starts_only_at_committed_normal_phase(void) {
    constexpr uint64_t shot_start_us = 2000000;
    constexpr uint64_t normal_start_us = 3400000;
    constexpr uint64_t machine_end_us = 4000000;
    bool preinfusion_enabled = true;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    coffee_bookoo_timer_phase_observer_t observer = {};
    coffee_bookoo_timer_event_queue_t handoff = {};
    coffee_bookoo_timer_event_t event = {};
    coffee_bookoo_timer_owner_t scale_timer = {};
    coffee_shot_live_summary_t live = {};
    const uint8_t address[6] = {6, 5, 4, 3, 2, 1};
    coffee_bookoo_timer_event_queue_init(&handoff);
    recorder.configure(nullptr, nullptr, make_start, &preinfusion_enabled);
    recorder.qualified_cycle(shot_start_us - 1000000, 90.0f, 0.0f, false);
    recorder.qualified_cycle(shot_start_us, 90.0f, 0.0f, true);
    recorder.live_summary(&live);
    assert(live.phase == COFFEE_SHOT_LIVE_MACHINE);
    assert(!observe(&observer, live, true, true,
        shot_start_us + 100000, 9, &handoff));
    assert(!coffee_bookoo_timer_event_queue_pop(&handoff, &event));

    const uint64_t qualification_us = shot_start_us + 1000000;
    assert(observe(&observer, live, true, false,
        qualification_us, 9, &handoff));
    assert(coffee_bookoo_timer_event_queue_pop(&handoff, &event));
    assert(event.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
           (event.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) == 0 &&
           event.phase_at_us == qualification_us &&
           event.phase_boundary_us == shot_start_us &&
           event.shot_start_us == shot_start_us);
    assert(coffee_bookoo_timer_begin(&scale_timer, &event,
        shot_start_us - 1, 9, 1, address, qualification_us, 5000000));
    assert(coffee_bookoo_timer_mark_submitted(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, qualification_us + 1,
        5000000));
    assert(coffee_bookoo_timer_complete(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_RESET, 0, qualification_us + 100));
    assert(scale_timer.status.state ==
           COFFEE_BOOKOO_TIMER_STATE_WAITING_FOR_START);

    coffee_shot_preinfusion_t preinfusion = {};
    preinfusion.has_bloom_start_us = 1;
    preinfusion.has_bloom_end_us = 1;
    preinfusion.has_normal_brew_start_us = 1;
    preinfusion.bloom_start_us = shot_start_us + 100000;
    preinfusion.bloom_end_us = normal_start_us;
    preinfusion.normal_brew_start_us = normal_start_us;
    recorder.preinfusion_update(preinfusion);
    recorder.live_summary(&live);
    assert(!observe(&observer, live, true, false,
        normal_start_us - 1000, 9, &handoff));
    assert(observe(&observer, live, true, false,
        normal_start_us, 9, &handoff));
    assert(coffee_bookoo_timer_event_queue_pop(&handoff, &event));
    assert(event.phase == COFFEE_BOOKOO_TIMER_PHASE_START &&
           event.phase_at_us == normal_start_us &&
           event.phase_boundary_us == normal_start_us &&
           event.shot_start_us == shot_start_us);
    assert(coffee_bookoo_timer_start(&scale_timer, &event));
    assert(coffee_bookoo_timer_next_command(&scale_timer) ==
           COFFEE_BOOKOO_TIMER_COMMAND_START);
    assert(coffee_bookoo_timer_mark_submitted(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_START, normal_start_us, 5000000));
    assert(coffee_bookoo_timer_complete(&scale_timer,
        COFFEE_BOOKOO_TIMER_COMMAND_START, 0, normal_start_us + 1000));

    recorder.qualified_cycle(machine_end_us, 90.0f, 0.0f, false);
    recorder.live_summary(&live);
    assert(live.phase == COFFEE_SHOT_LIVE_IDLE &&
           live.completed.available &&
           live.completed.machine_end_us == machine_end_us);
    assert(observe(&observer, live, true, false,
        machine_end_us, 9, &handoff));
    assert(coffee_bookoo_timer_event_queue_pop(&handoff, &event));
    assert(event.phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
           event.phase_at_us == machine_end_us);
    assert(coffee_bookoo_timer_end(&scale_timer, &event,
        machine_end_us, 5000000));
    assert(coffee_bookoo_timer_next_command(&scale_timer) ==
           COFFEE_BOOKOO_TIMER_COMMAND_STOP);
}

int main() {
    test_timer_phase_composes_recorder_to_ble_handoff();
    test_preinfusion_starts_only_at_committed_normal_phase();
    puts("bookoo telemetry phase to BLE handoff witness passed");
    return 0;
}
