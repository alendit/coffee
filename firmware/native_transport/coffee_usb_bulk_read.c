#include "coffee_usb_bulk_read.h"

size_t coffee_usb_bulk_read(uint8_t *destination, size_t length,
                            uint32_t timeout_ms,
                            const coffee_usb_bulk_read_ops_t *ops,
                            coffee_usb_bulk_read_stats_t *stats) {
    if ((length != 0 && destination == NULL) || ops == NULL ||
        ops->read_available == NULL || ops->poll_usb == NULL ||
        ops->yield == NULL || ops->now_ms == NULL) {
        return 0;
    }
    uint64_t started_ms = ops->now_ms(ops->context);
    size_t received = 0;
    uint8_t empty_polls = 0;
    uint8_t polls_per_yield = ops->empty_polls_per_yield == 0 ? 1 :
                              ops->empty_polls_per_yield;
    while (received < length) {
        size_t count = ops->read_available(ops->context,
                                           destination + received,
                                           length - received);
        if (count > length - received) return received;
        if (count != 0) {
            received += count;
            if (stats != NULL) stats->bytes_read += count;
            empty_polls = 0;
            continue;
        }
        if (ops->now_ms(ops->context) - started_ms >= timeout_ms) {
            return received;
        }

        // Input already in MicroPython's shared stdio ring is drained without
        // polling TinyUSB. Poll only when that ring is empty.
        if (stats != NULL) ++stats->poll_count;
        ops->poll_usb(ops->context);
        count = ops->read_available(ops->context,
                                    destination + received,
                                    length - received);
        if (count > length - received) return received;
        if (count != 0) {
            received += count;
            if (stats != NULL) stats->bytes_read += count;
            empty_polls = 0;
            continue;
        }
        if (ops->now_ms(ops->context) - started_ms >= timeout_ms) {
            return received;
        }
        if (++empty_polls >= polls_per_yield) {
            if (stats != NULL) ++stats->yield_count;
            ops->yield(ops->context);
            empty_polls = 0;
        }
    }
    return received;
}
