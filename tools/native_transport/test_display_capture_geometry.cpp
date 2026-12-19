// Production capture entry points with a simulated panel, clock and mutex.
#include "display_capture.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>

static const char id[] = "0123456789abcdef0123456789abcdef";
static const char other[] = "fedcba9876543210fedcba9876543210";
static const char runtime[] = "live";
static bool locked, denied, no_memory, wrong_size;
static unsigned allocations, reads, rotation_timeouts;
static coffee_display_geometry_t geometry;
static coffee_display_capture_status_t result;
static uint8_t rgb[COFFEE_DISPLAY_CAPTURE_BYTES];

extern "C" bool coffee_display_capture_runtime(const char *token) {
    return token && !strcmp(runtime, token);
}
extern "C" bool coffee_display_capture_lock(uint32_t wait) {
    assert(!locked);
    assert(wait == 0 || wait == 20 || wait == UINT32_MAX);
    if (wait != UINT32_MAX && denied) {
        if (wait == 20) ++rotation_timeouts;
        return false;
    }
    locked = true;
    return true;
}
extern "C" void coffee_display_capture_unlock() {
    assert(locked);
    locked = false;
}
extern "C" void coffee_display_geometry_snapshot(coffee_display_geometry_t *out) {
    *out = geometry;
}
extern "C" uint8_t *coffee_display_capture_alloc() {
    assert(!locked);
    ++allocations;
    return no_memory ? nullptr : rgb;
}
extern "C" uint64_t coffee_display_capture_clock() {
    assert(!locked);
    return 1001;
}
extern "C" bool coffee_display_capture_rgb(void *canvas, const coffee_display_geometry_t *g,
                                           uint8_t *out) {
    assert(!locked && canvas == &geometry && out == rgb);
    if (wrong_size) return false;
    // Simulate workspace access while the display task holds the only pixel loan.
    uint8_t byte = 0;
    assert(coffee_data_plane_display_capture_status(id, runtime, &result) == COFFEE_DISPLAY_CAPTURE_OK);
    assert(result.state == 2);
    assert(coffee_data_plane_display_capture_release(id, runtime) == COFFEE_DISPLAY_CAPTURE_BUSY);
    assert(coffee_data_plane_display_capture_read(id, runtime, 0, 1, &byte, &result) ==
           COFFEE_DISPLAY_CAPTURE_NOT_READY);
    ++reads;
    for (unsigned pixel = 0; pixel < (unsigned)g->width * g->height; ++pixel) {
        out[pixel * 3] = 11 + pixel * 7;
        out[pixel * 3 + 1] = 22 + pixel * 13;
        out[pixel * 3 + 2] = 33 + pixel * 19;
    }
    return true;
}

static void open_display(uint8_t rotation, uint32_t generation) {
    assert(coffee_display_geometry_for_rotation(rotation, &geometry));
    geometry.generation = generation;
    assert(coffee_display_capture_lock(UINT32_MAX));
    coffee_display_capture_open_locked(true);
    coffee_display_capture_unlock();
}
static void present(uint64_t time) {
    coffee_display_capture_present(time);
    assert(!locked);
}
static void request() {
    assert(coffee_data_plane_display_capture_request(id, runtime, &result) == COFFEE_DISPLAY_CAPTURE_OK);
    assert(!locked);
}
static void release() {
    assert(coffee_data_plane_display_capture_release(id, runtime) == COFFEE_DISPLAY_CAPTURE_OK);
    assert(coffee_data_plane_display_capture_status(id, runtime, &result) ==
           COFFEE_DISPLAY_CAPTURE_NOT_FOUND);
}
static void failure(const char *error) {
    request(); // Repeating the same ID returns the retained failure.
    assert(result.state == 4 && !strcmp(result.error, error));
    assert(coffee_data_plane_display_capture_request(other, runtime, &result) ==
           COFFEE_DISPLAY_CAPTURE_BUSY);
    release();
}
static void rotate(uint8_t rotation, uint32_t generation) {
    assert(coffee_display_geometry_for_rotation(rotation, &geometry));
    geometry.generation = generation;
    coffee_display_capture_rotate(generation);
    assert(!locked);
}

static void orientation() {
    open_display(0, 7);
    present(1000);
    request();
    assert(result.state == 1 && result.rotation == 0 && result.width == 240 && result.height == 320);
    assert(result.stride_bytes == 720 && result.byte_count == 230400);
    coffee_display_capture_service(&geometry, true);
    rotate(1, 8);
    present(2000);
    uint8_t tail[3] = {};
    assert(coffee_data_plane_display_capture_read(id, runtime, 230397, 3, tail, &result) ==
           COFFEE_DISPLAY_CAPTURE_OK);
    assert(result.state == 3 && result.rotation == 0 && result.display_geometry_generation == 7);
    assert(result.width == 240 && result.height == 320 && result.display_awake);
    assert(tail[0] == uint8_t(11 + 76799 * 7));
    release();

    request();
    assert(result.width == 320 && result.height == 240 && result.rotation == 1);
    rotate(2, 9);
    failure("display_rotation_changed");
    present(2500);
    request();
    // A reader holds the mutex across the entire invalidation budget.
    // The next service must reject the old job before borrowing pixels.
    denied = true;
    rotate(3, 10);
    denied = false;
    assert(rotation_timeouts == 1);
    request();
    assert(result.state == 1 && result.display_geometry_generation == 9);
    coffee_display_capture_service(&geometry, false);
    failure("display_rotation_changed");
    assert(reads == 1 && allocations == 1);
}

static void lifecycle() {
    assert(coffee_display_geometry_for_rotation(1, &geometry));
    for (auto bad : {"", "a", "0123456789ABCDEF0123456789ABCDEF", "0123456789abcdef0123456789abcdef0"}) {
        assert(coffee_data_plane_display_capture_request(bad, runtime, &result) ==
               COFFEE_DISPLAY_CAPTURE_INVALID_ID);
    }
    assert(coffee_data_plane_display_capture_request(id, "old", &result) ==
           COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME);
    denied = true;
    assert(coffee_data_plane_display_capture_request(id, runtime, &result) == COFFEE_DISPLAY_CAPTURE_BUSY);
    denied = false;
    failure("display_unavailable");
    open_display(1, 9);
    failure("frame_unavailable");
    for (unsigned n = 0; n < 41; ++n) present(960 + n);
    no_memory = true;
    request();
    coffee_display_capture_service(&geometry, true);
    failure("allocation_failed");
    no_memory = false;
    wrong_size = true;
    request();
    coffee_display_capture_service(&geometry, true);
    failure("unsupported_dimensions");
    wrong_size = false;
    request();
    coffee_display_capture_service(&geometry, false);
    request();
    assert(result.state == 3 && !result.display_awake && result.captured_at_us == 1001);
    assert(result.presented_generation == 41 && result.presented_at_us == 1000);
    assert(allocations == 2 && reads == 1);
    uint8_t page[4097] = {};
    auto read = [&](uint32_t off, uint16_t count) {
        return coffee_data_plane_display_capture_read(id, runtime, off, count, page, &result);
    };
    assert(read(0, 3) == COFFEE_DISPLAY_CAPTURE_OK && page[0] == 11 && page[1] == 22 && page[2] == 33);
    assert(read(4096, 4096) == COFFEE_DISPLAY_CAPTURE_OK);
    for (unsigned i = 0; i < 4096; ++i) {
        const unsigned offset = i + 4096, pixel = offset / 3;
        assert(page[i] == uint8_t(offset % 3 == 0 ? pixel * 7 + 11 :
                                  offset % 3 == 1 ? pixel * 13 + 22 : pixel * 19 + 33));
    }
    assert(read(230397, 3) == COFFEE_DISPLAY_CAPTURE_OK);
    assert(page[0] == uint8_t(76799 * 7 + 11) && page[1] == uint8_t(76799 * 13 + 22) &&
           page[2] == uint8_t(76799 * 19 + 33));
    assert(coffee_data_plane_display_capture_read(id, "old", 0, 1, page, &result)
           == COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME);
    assert(read(0, 0) == COFFEE_DISPLAY_CAPTURE_INVALID_RANGE);
    assert(read(0, 4097) == COFFEE_DISPLAY_CAPTURE_INVALID_RANGE);
    assert(read(230398, 3) == COFFEE_DISPLAY_CAPTURE_INVALID_RANGE);
    assert(read(UINT32_MAX, 1) == COFFEE_DISPLAY_CAPTURE_INVALID_RANGE);
    assert(coffee_data_plane_display_capture_read(other, runtime, 0, 1, page, &result) ==
           COFFEE_DISPLAY_CAPTURE_ID_MISMATCH);
    assert(coffee_data_plane_display_capture_release(other, runtime) == COFFEE_DISPLAY_CAPTURE_ID_MISMATCH);
    release();
}
int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "geometry")) orientation();
    else {
        assert(!strcmp(argv[1], "lifecycle"));
        lifecycle();
    }
    assert(!locked);
}
