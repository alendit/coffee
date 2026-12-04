#include "display_capture.h"

#include <assert.h>
#include <stdint.h>
#include <vector>

class Canvas {
public:
    Canvas(int width, int height, uint8_t tag)
        : reads(0), _width(width), _height(height), _tag(tag) {}
    int width() const { return _width; }
    int height() const { return _height; }
    void readRectRGB(int x, int y, int width, int height, uint8_t *out) {
        assert(x == 0 && y == 0 && width == _width && height == _height);
        ++reads;
        for (int pixel = 0; pixel < width * height; ++pixel) {
            out[pixel * 3] = _tag;
            out[pixel * 3 + 1] = (uint8_t)pixel;
            out[pixel * 3 + 2] = (uint8_t)(pixel >> 8);
        }
    }
    int reads;
private:
    int _width;
    int _height;
    uint8_t _tag;
};

int main() {
    using namespace coffee_display_capture;
    const char *portrait_id = "0123456789abcdef0123456789abcdef";
    const char *pending_id = "fedcba9876543210fedcba9876543210";
    const char *landscape_id = "00112233445566778899aabbccddeeff";
    std::vector<uint8_t> portrait_pixels(COFFEE_DISPLAY_CAPTURE_BYTES);
    Slot portrait = {};
    portrait.pixels = portrait_pixels.data();
    coffee_display_geometry_t portrait_geometry = {};
    assert(coffee_display_geometry_for_rotation(0, &portrait_geometry));
    portrait_geometry.generation = 7;
    assert(request(&portrait, portrait_id, true, true,
                   &portrait_geometry) == kOk);
    assert(portrait.state == kPending && portrait.rotation == 0);
    assert(portrait.width == 240 && portrait.height == 320);
    assert(portrait.stride_bytes == 720 && portrait.byte_count == 230400);
    assert(begin_copy(&portrait));
    Canvas portrait_canvas(240, 320, 11);
    assert(copy_presented_frame(portrait_canvas, &portrait,
                                portrait_geometry));
    assert(finish_copy(&portrait, true, 8, 100, 101, true, nullptr));
    assert(portrait.state == kReady && portrait.display_geometry_generation == 7);
    uint8_t tail[3] = {};
    assert(read(&portrait, portrait_id, portrait.byte_count - 3, 3, tail) == kOk);
    assert(tail[0] == 11);

    Slot pending = {};
    assert(request(&pending, pending_id, true, true,
                   &portrait_geometry) == kOk);
    assert(invalidate_pending_for_rotation(&pending, 8));
    assert(pending.state == kFailed &&
           strcmp(pending.error, "display_rotation_changed") == 0);

    std::vector<uint8_t> landscape_pixels(COFFEE_DISPLAY_CAPTURE_BYTES);
    Slot landscape = {};
    landscape.pixels = landscape_pixels.data();
    coffee_display_geometry_t landscape_geometry = {};
    assert(coffee_display_geometry_for_rotation(1, &landscape_geometry));
    landscape_geometry.generation = 8;
    assert(request(&landscape, landscape_id, true, true,
                   &landscape_geometry) == kOk);
    assert(landscape.width == 320 && landscape.height == 240);
    assert(landscape.byte_count == portrait.byte_count);
    assert(begin_copy(&landscape));
    Canvas landscape_canvas(320, 240, 22);
    assert(copy_presented_frame(landscape_canvas, &landscape,
                                landscape_geometry));
    assert(finish_copy(&landscape, true, 9, 200, 201, true, nullptr));
    assert(landscape.rotation == 1 && landscape.display_geometry_generation == 8);
    uint8_t first[3] = {};
    assert(read(&landscape, landscape_id, 0, 3, first) == kOk);
    assert(first[0] == 22);

    // A ready frame retains its original geometry and pixels after a new frame.
    assert(portrait.width == 240 && portrait.height == 320);
    assert(portrait_pixels[0] == 11);
    return 0;
}
