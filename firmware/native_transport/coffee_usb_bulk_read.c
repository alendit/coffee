#include "coffee_usb_bulk_read.h"

typedef struct {
    uint64_t opaque[3];
} coffee_usb_drain_t;

extern void coffee_usb_drain_start(coffee_usb_drain_t *storage, uint64_t started,
                                   uint32_t length, uint32_t timeout, bool update);
extern uint8_t coffee_usb_drain_read(coffee_usb_drain_t *storage, uint32_t count,
                                     uint64_t now, coffee_usb_bulk_read_stats_t *stats,
                                     uint32_t *received);

size_t coffee_usb_bulk_read(uint8_t *destination, uint32_t length,
                            uint32_t timeout_ms, bool update,
                            coffee_usb_bulk_read_stats_t *stats) {
    if (!destination || !length) return 0;
    coffee_usb_drain_t drain;
    coffee_usb_drain_start(&drain, coffee_usb_clock_ms(), length, timeout_ms, update);
    uint32_t received = 0;
    for (;;) {
        uint32_t count = coffee_usb_ring(destination + received, length - received);
        switch (coffee_usb_drain_read(&drain, count, count ? 0 : coffee_usb_clock_ms(),
                                      stats, &received)) {
            case COFFEE_DRAIN_MORE: break;
            case COFFEE_DRAIN_POLL: coffee_usb_poll(); break;
            case COFFEE_DRAIN_VM: coffee_usb_yield(); break;
            case COFFEE_DRAIN_PAUSE: coffee_usb_pause(); break;
            default: return received;
        }
    }
}
