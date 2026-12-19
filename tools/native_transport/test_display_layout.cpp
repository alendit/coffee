// Exercise production frame admission, parser reservation and handoff.
// Only PSRAM, the clock and the platform locks are substituted.
#include "data_plane.h"
#include "display_model.h"
#include "display_rotation_state.hpp"
#include <cassert>
#include <cstdlib>
#include <cstring>

static bool fail_allocation;
static unsigned allocations;
static constexpr uint32_t MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
static void *heap_caps_calloc(size_t count, size_t size, uint32_t caps) {
    ++allocations;
    assert(count == 1 && size <= 32U * 1024U);
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return fail_allocation ? nullptr : std::calloc(count, size);
}

static bool s_lock;
#define portENTER_CRITICAL(lock) do { assert(!*(lock)); *(lock) = true; } while (0)
#define portEXIT_CRITICAL(lock) do { assert(*(lock)); *(lock) = false; } while (0)
static constexpr int pdTRUE = 1;
static constexpr uint32_t portMAX_DELAY = UINT32_MAX;
struct Semaphore { bool locked; };
static Semaphore fake_mutex = {};
static Semaphore *s_display_ui_mutex = &fake_mutex;
static int xSemaphoreTake(Semaphore *mutex, uint32_t timeout) {
    assert(!s_lock && (timeout == 0 || timeout == portMAX_DELAY));
    if (mutex->locked) return 0;
    mutex->locked = true;
    return pdTRUE;
}
static void xSemaphoreGive(Semaphore *mutex) {
    assert(!s_lock && mutex->locked);
    mutex->locked = false;
}
static coffee_data_plane_status_t s_status = {};
static uint64_t fake_now_us = 1233;
static uint64_t now_us() { assert(!s_lock); return ++fake_now_us; }

extern "C" void coffee_slot_lock(bool enter) {
    if (enter) portENTER_CRITICAL(&s_lock);
    else portEXIT_CRITICAL(&s_lock);
}
extern "C" uint64_t coffee_slot_clock() { return now_us(); }
extern "C" void coffee_test_panel_invalidate();
extern "C" void coffee_test_panel_status(coffee_data_plane_status_t *);
static const coffee_data_plane_status_t &panel_status() {
    coffee_test_panel_status(&s_status);
    return s_status;
}
#include "display_layout.hpp"

static void set_graph_u32(coffee_display_ui_command_t *command, size_t first,
                          uint32_t value) {
    uint16_t low = static_cast<uint16_t>(value);
    uint16_t high = static_cast<uint16_t>(value >> 16);
    std::memcpy(&command->args[first], &low, sizeof(low));
    std::memcpy(&command->args[first + 1], &high, sizeof(high));
}

static bool validate(const coffee_display_ui_command_t *commands, size_t count,
                     const coffee_display_ui_graph_t *graph, uint32_t expected = 0) {
    return coffee_data_plane_display_ui_validate_for_geometry(commands, count, graph, expected);
}
static bool submit(const coffee_display_ui_command_t *commands, size_t count,
                   const coffee_display_ui_graph_t *graph, uint32_t expected = 0) {
    return coffee_data_plane_display_ui_submit_for_geometry(commands, count, graph, expected);
}

static void storage() {
    coffee_display_ui_command_t *commands = nullptr;
    coffee_display_ui_graph_t *graph = nullptr;
    assert(!coffee_layout_parse_begin(&commands, &graph));
    fail_allocation = true;
    assert(!coffee_layout_open());
    assert(!coffee_layout_parse_begin(&commands, &graph));
    assert(!panel_status().display_ui_storage_available && panel_status().display_ui_errors == 1);
    fail_allocation = false;
    assert(!coffee_layout_open());
    assert(allocations == 1 && panel_status().display_ui_errors == 1);
}

static void parser() {
    assert(coffee_layout_open() && panel_status().display_ui_storage_available);
    coffee_display_ui_command_t *commands = nullptr, *other = nullptr;
    coffee_display_ui_graph_t *graph = nullptr, *other_graph = nullptr;
    assert(coffee_layout_parse_begin(&commands, &graph));
    assert(commands && graph);
    commands[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    for (size_t i = 1; i < COFFEE_DISPLAY_UI_MAX_COMMANDS; ++i)
        commands[i].opcode = COFFEE_DISPLAY_UI_FILL_CIRCLE;
    commands[COFFEE_DISPLAY_UI_MAX_COMMANDS - 1].color = 7;
    // A competing parser cannot overwrite this lease, even on a reattach.
    assert(coffee_layout_open() && allocations == 1);
    assert(!coffee_layout_parse_begin(&other, &other_graph));
    assert(submit(commands, COFFEE_DISPLAY_UI_MAX_COMMANDS, nullptr));
    coffee_layout_parse_end();
    assert(coffee_layout_parse_begin(&other, &other_graph));
    assert(other == commands && other_graph == graph);
    other[COFFEE_DISPLAY_UI_MAX_COMMANDS - 1].color = 8;
    coffee_display_layout_t frame = {};
    assert(coffee_layout_snapshot(&frame));
    assert(frame.count == COFFEE_DISPLAY_UI_MAX_COMMANDS);
    assert(frame.commands[frame.count - 1].color == 7);
    coffee_layout_parse_end();
}

static void primitives() {
    assert(coffee_layout_open());

    assert(coffee_rotation_open_locked(0, 240, 320));
    coffee_display_ui_command_t frame[COFFEE_DISPLAY_UI_MAX_COMMANDS + 1] = {};
    frame[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    frame[0].color = 0xffff;
    frame[1].opcode = COFFEE_DISPLAY_UI_TEXT;
    frame[1].args[0] = 239;
    frame[1].args[1] = 319;
    std::memcpy(frame[1].payload.text, "ok", 3);
    assert(validate(frame, 2, nullptr));
    assert(!validate(frame + 1, 1, nullptr));
    frame[1].args[0] = 240;
    assert(!validate(frame, 2, nullptr));
    frame[1].args[0] = 239;
    frame[1].args[1] = 320;
    assert(!validate(frame, 2, nullptr));
    frame[1].args[1] = 319;
    frame[1].payload.text[0] = 1;
    assert(!validate(frame, 2, nullptr));

    frame[1] = {};
    frame[1].opcode = COFFEE_DISPLAY_UI_TEXT;
    frame[1].args[0] = 319;
    frame[1].args[1] = 239;
    std::memcpy(frame[1].payload.text, "landscape", 10);
    assert(coffee_rotation_open_locked(1, 320, 240));
    assert(validate(frame, 2, nullptr));
    assert(!validate(
        frame, 2, nullptr, 1));
    frame[1].args[0] = 320;
    assert(!validate(frame, 2, nullptr));
    frame[1].args[0] = 319;
    frame[1].args[1] = 240;
    assert(!validate(frame, 2, nullptr));
    assert(coffee_rotation_open_locked(0, 240, 320));

    frame[1] = {};
    frame[1].opcode = COFFEE_DISPLAY_UI_ARC;
    frame[1].args[0] = 10; frame[1].args[1] = 10;
    frame[1].args[2] = 33; frame[1].args[3] = 4;
    frame[1].args[4] = 0; frame[1].args[5] = 90;
    assert(!validate(frame, 2, nullptr));
    frame[1].args[2] = 32;
    frame[1].args[5] = 361;
    assert(!validate(frame, 2, nullptr));

    for (size_t i = 1; i < COFFEE_DISPLAY_UI_MAX_COMMANDS + 1; ++i)
        frame[i].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    assert(validate(
        frame, COFFEE_DISPLAY_UI_MAX_COMMANDS, nullptr));
    assert(!validate(
        frame, COFFEE_DISPLAY_UI_MAX_COMMANDS + 1, nullptr));

    coffee_display_ui_graph_t graph = {};
    frame[1] = {};
    frame[1].opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
    frame[1].args[0] = 0;
    frame[1].args[1] = -32768;
    set_graph_u32(&frame[1], 2, 40000);
    assert(!validate(frame, 2, nullptr));
    assert(validate(frame, 2, &graph));
    set_graph_u32(&frame[1], 2, 99);
    assert(!validate(frame, 2, &graph));
    set_graph_u32(&frame[1], 2, 100);
    frame[2] = frame[1];
    assert(!validate(frame, 3, &graph));
}

static void publication() {
    coffee_display_layout_t frame = {};
    auto &commands = frame.commands;
    auto &generation = frame.generation;
    auto &count = frame.count;
    auto &graph = frame.graph;
    coffee_display_ui_command_t first[2] = {};
    first[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    first[0].color = 11;
    first[1].opcode = COFFEE_DISPLAY_UI_TEXT;
    first[1].args[0] = 20;
    first[1].args[1] = 30;
    std::memcpy(first[1].payload.text, "old", 4);
    coffee_display_ui_command_t same[2] = {first[0], first[1]};
    assert(!validate(first, 2, nullptr));
    assert(!submit(first, 2, nullptr));
    assert(!fake_mutex.locked);
    assert(coffee_layout_open());
    assert(!coffee_layout_snapshot(&frame));
    assert(!fake_mutex.locked); // Before the first frame, no uninitialized buffer is exposed.
    assert(submit(first, 2, nullptr));
    assert(panel_status().display_ui_generation == 1);
    assert(panel_status().display_ui_command_count == 2);
    assert(panel_status().display_ui_last_publish_us == 1234);

    // Mutating caller memory cannot change the active mailbox. Republishing
    // the original normalized bytes refreshes freshness without a new content
    // generation or redraw trigger.
    first[0].color = 99;
    assert(submit(same, 2, nullptr));
    assert(panel_status().display_ui_generation == 1);
    assert(panel_status().display_ui_last_publish_us == 1235);
    assert(panel_status().display_ui_available == 1);

    // Publication time remains diagnostic; availability owns stale state.
    const uint64_t stale_at = panel_status().display_ui_last_publish_us + 1000001;
    fake_now_us = stale_at - 1;
    coffee_test_panel_invalidate();
    assert(submit(same, 2, nullptr));
    assert(panel_status().display_ui_generation == 1);
    assert(panel_status().display_ui_last_publish_us == stale_at);
    assert(panel_status().display_ui_stale == 0);

    assert(coffee_layout_snapshot(&frame));
    assert(count == 2 && generation == 1 && commands[0].color == 11);
    assert(std::strcmp(commands[1].payload.text, "old") == 0);

    // Text is command content: changing it increments the generation and
    // publishes a complete new buffer.
    std::memcpy(same[1].payload.text, "new", 4);
    const uint64_t before_busy_publish = panel_status().display_ui_last_publish_us;
    coffee_display_ui_command_t third = {};
    third.opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    third.color = 33;
    assert(!fake_mutex.locked);
    fake_mutex.locked = true;
    assert(!coffee_layout_snapshot(&frame));
    assert(!submit(&third, 1, nullptr));
    fake_mutex.locked = false;
    assert(commands[0].color == 11);
    assert(panel_status().display_ui_generation == 1);
    assert(panel_status().display_ui_last_publish_us == before_busy_publish);
    assert(!fake_mutex.locked);

    assert(submit(same, 2, nullptr));
    assert(panel_status().display_ui_generation == 2);
    assert(generation == 1 && std::strcmp(commands[1].payload.text, "old") == 0);
    assert(panel_status().display_ui_last_publish_us == before_busy_publish + 1);
    assert(coffee_layout_snapshot(&frame));
    assert(count == 2 && generation == 2 && commands[1].payload.text[0] == 'n');
    assert(!fake_mutex.locked);

    // A changed frame length is also a content revision.
    assert(submit(&third, 1, nullptr));
    assert(panel_status().display_ui_generation == 3);
    assert(panel_status().display_ui_command_count == 1);
    assert(coffee_layout_snapshot(&frame));
    assert(count == 1 && generation == 3 && commands[0].color == 33);
    assert(!fake_mutex.locked);

    coffee_display_ui_command_t graph_frame[2] = {};
    graph_frame[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    graph_frame[0].color = 11;
    graph_frame[1].opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
    graph_frame[1].args[0] = 0x0f;
    graph_frame[1].args[1] = 940;
    set_graph_u32(&graph_frame[1], 2, 40000);
    set_graph_u32(&graph_frame[1], 4, 15000);
    coffee_display_ui_graph_t graph_input = {};
    graph_input.trace[0] = 23;
    assert(submit(graph_frame, 2, &graph_input));
    assert(panel_status().display_ui_generation == 4);
    assert(coffee_layout_snapshot(&frame));
    assert(count == 2 && generation == 4);
    assert(graph.trace[0] == 23);
    assert(!fake_mutex.locked);
    assert(submit(graph_frame, 2, &graph_input));
    assert(panel_status().display_ui_generation == 4);
    graph_input.trace[0] = 24;
    assert(submit(graph_frame, 2, &graph_input));
    assert(graph.trace[0] == 23); // The renderer still owns its old snapshot.
    assert(panel_status().display_ui_generation == 5);
    assert(coffee_layout_snapshot(&frame));
    assert(count == 2 && generation == 5 && graph.trace[0] == 24);
    assert(!fake_mutex.locked);

    // A frame composed for the old dimensions cannot survive a rotation.
    assert(coffee_rotation_open_locked(0, 240, 320));
    assert(!coffee_layout_snapshot(&frame));
    assert(!fake_mutex.locked);
    assert(!submit(
        same, 2, nullptr, 1));
    assert(submit(
        same, 2, nullptr, 2));
    assert(coffee_layout_snapshot(&frame));
    assert(frame.geometry_generation == 2 && commands[1].payload.text[0] == 'n');
    assert(!fake_mutex.locked);
    assert(graph.trace[0] == 0);
    // The rotation lock can invalidate a retained layout before the
    // geometry changes. An old detached buffer must remain intact.
    assert(coffee_layout_lock(false));
    coffee_layout_invalidate_locked();
    coffee_layout_unlock();
    assert(!coffee_layout_snapshot(&frame));
    assert(commands[1].payload.text[0] == 'n');
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "storage")) storage();
    else if (!std::strcmp(argv[1], "parser")) parser();
    else if (!std::strcmp(argv[1], "primitives")) primitives();
    else if (!std::strcmp(argv[1], "publication")) publication();
    else return 1;
    assert(!s_lock && !fake_mutex.locked);
}
