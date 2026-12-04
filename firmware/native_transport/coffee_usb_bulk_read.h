#ifndef COFFEE_USB_BULK_READ_H
#define COFFEE_USB_BULK_READ_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *context;
    size_t (*read_available)(void *context, uint8_t *destination,
                             size_t capacity);
    void (*poll_usb)(void *context);
    void (*yield)(void *context);
    uint64_t (*now_ms)(void *context);
    uint8_t empty_polls_per_yield;
} coffee_usb_bulk_read_ops_t;

typedef struct {
    uint64_t bytes_read;
    uint32_t poll_count;
    uint32_t yield_count;
} coffee_usb_bulk_read_stats_t;

size_t coffee_usb_bulk_read(uint8_t *destination, size_t length,
                            uint32_t timeout_ms,
                            const coffee_usb_bulk_read_ops_t *ops,
                            coffee_usb_bulk_read_stats_t *stats);

#endif
