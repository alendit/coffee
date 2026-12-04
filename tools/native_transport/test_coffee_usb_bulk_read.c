#include "coffee_usb_bulk_read.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define RING_BYTES 260U
#define DATA_BYTES 1024U

typedef struct {
    uint8_t ring[RING_BYTES];
    size_t get_index;
    size_t put_index;
    uint8_t source[DATA_BYTES];
    size_t source_bytes;
    size_t source_index;
    unsigned poll_count;
    unsigned yield_count;
    uint64_t now_ms;
} fake_usb_t;

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #expression); \
        return false; \
    } \
} while (0)

static size_t ring_available(const fake_usb_t *usb) {
    return (RING_BYTES + usb->put_index - usb->get_index) % RING_BYTES;
}

static size_t ring_free(const fake_usb_t *usb) {
    return RING_BYTES - ring_available(usb) - 1U;
}

static size_t read_available(void *context, uint8_t *destination,
                             size_t capacity) {
    fake_usb_t *usb = context;
    size_t count = ring_available(usb);
    if (count > capacity) count = capacity;
    for (size_t i = 0; i < count; ++i) {
        destination[i] = usb->ring[usb->get_index];
        usb->get_index = (usb->get_index + 1U) % RING_BYTES;
    }
    return count;
}

static void poll_usb(void *context) {
    fake_usb_t *usb = context;
    ++usb->poll_count;
    size_t count = usb->source_bytes - usb->source_index;
    if (count > ring_free(usb)) count = ring_free(usb);
    for (size_t i = 0; i < count; ++i) {
        usb->ring[usb->put_index] = usb->source[usb->source_index++];
        usb->put_index = (usb->put_index + 1U) % RING_BYTES;
    }
}

static void yield_reader(void *context) {
    fake_usb_t *usb = context;
    ++usb->yield_count;
    ++usb->now_ms;
}

static uint64_t now_ms(void *context) {
    return ((fake_usb_t *)context)->now_ms;
}

static coffee_usb_bulk_read_ops_t operations(fake_usb_t *usb) {
    coffee_usb_bulk_read_ops_t ops = {
        .context = usb,
        .read_available = read_available,
        .poll_usb = poll_usb,
        .yield = yield_reader,
        .now_ms = now_ms,
        .empty_polls_per_yield = 1,
    };
    return ops;
}

static void fill_source(fake_usb_t *usb, size_t length) {
    memset(usb, 0, sizeof(*usb));
    usb->source_bytes = length;
    for (size_t i = 0; i < length; ++i) {
        usb->source[i] = (uint8_t)(i * 73U + 19U);
    }
    if (length >= 3) {
        usb->source[0] = '\r';
        usb->source[1] = '\0';
        usb->source[2] = 0x03;
    }
}

static bool test_binary_bytes_and_poll_amortization(void) {
    fake_usb_t usb;
    fill_source(&usb, DATA_BYTES);
    uint8_t received[DATA_BYTES];
    coffee_usb_bulk_read_stats_t stats = {};
    coffee_usb_bulk_read_ops_t ops = operations(&usb);
    CHECK(coffee_usb_bulk_read(received, sizeof(received), 5, &ops, &stats) ==
          sizeof(received));
    CHECK(memcmp(received, usb.source, sizeof(received)) == 0);
    CHECK(received[0] == '\r' && received[1] == '\0' && received[2] == 0x03);
    CHECK(usb.poll_count == 4);
    CHECK(usb.poll_count < sizeof(received) / 100U);
    CHECK(usb.yield_count == 0);
    CHECK(stats.bytes_read == sizeof(received));
    CHECK(stats.poll_count == usb.poll_count);
    CHECK(stats.yield_count == usb.yield_count);
    return true;
}

static bool test_timeout_returns_exact_partial_bytes(void) {
    fake_usb_t usb;
    fill_source(&usb, 300);
    uint8_t received[500];
    memset(received, 0xA5, sizeof(received));
    coffee_usb_bulk_read_stats_t stats = {};
    coffee_usb_bulk_read_ops_t ops = operations(&usb);
    size_t count = coffee_usb_bulk_read(received, sizeof(received), 2, &ops,
                                        &stats);
    CHECK(count == 300);
    CHECK(memcmp(received, usb.source, count) == 0);
    for (size_t i = count; i < sizeof(received); ++i) {
        CHECK(received[i] == 0xA5);
    }
    CHECK(usb.source_index == 300);
    CHECK(usb.poll_count == 4);
    CHECK(usb.yield_count == 2);
    CHECK(usb.now_ms == 2);
    CHECK(stats.bytes_read == count);
    CHECK(stats.poll_count == usb.poll_count);
    CHECK(stats.yield_count == usb.yield_count);
    return true;
}

static bool test_prebuffered_input_does_not_poll_usb(void) {
    fake_usb_t usb;
    fill_source(&usb, 3);
    usb.ring[0] = '\r';
    usb.ring[1] = '\0';
    usb.ring[2] = 0x03;
    usb.put_index = 3;
    uint8_t received[3] = {};
    coffee_usb_bulk_read_stats_t stats = {};
    coffee_usb_bulk_read_ops_t ops = operations(&usb);
    CHECK(coffee_usb_bulk_read(received, sizeof(received), 1, &ops, &stats) == 3);
    CHECK(received[0] == '\r' && received[1] == '\0' && received[2] == 0x03);
    CHECK(usb.poll_count == 0);
    CHECK(usb.yield_count == 0);
    CHECK(stats.bytes_read == 3);
    CHECK(stats.poll_count == 0 && stats.yield_count == 0);
    return true;
}

static bool test_bounded_empty_poll_yield_interval(void) {
    fake_usb_t usb;
    fill_source(&usb, 300);
    uint8_t received[500];
    coffee_usb_bulk_read_stats_t stats = {};
    coffee_usb_bulk_read_ops_t ops = operations(&usb);
    ops.empty_polls_per_yield = 4;
    size_t count = coffee_usb_bulk_read(received, sizeof(received), 2, &ops,
                                        &stats);
    CHECK(count == 300);
    CHECK(memcmp(received, usb.source, count) == 0);
    CHECK(usb.poll_count == 10);
    CHECK(usb.yield_count == 2);
    CHECK(usb.now_ms == 2);
    CHECK(stats.bytes_read == count);
    CHECK(stats.poll_count == usb.poll_count);
    CHECK(stats.yield_count == usb.yield_count);
    return true;
}

int main(void) {
    if (!test_binary_bytes_and_poll_amortization() ||
        !test_timeout_returns_exact_partial_bytes() ||
        !test_prebuffered_input_does_not_poll_usb() ||
        !test_bounded_empty_poll_yield_interval()) return 1;
    return 0;
}
