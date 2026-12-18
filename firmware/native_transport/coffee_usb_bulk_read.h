#ifndef COFFEE_USB_BULK_READ_H
#define COFFEE_USB_BULK_READ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_DRAIN_DONE 0U
#define COFFEE_DRAIN_MORE 1U
#define COFFEE_DRAIN_POLL 2U
#define COFFEE_DRAIN_VM 3U
#define COFFEE_DRAIN_PAUSE 4U

uint32_t coffee_usb_ring(uint8_t *destination, uint32_t capacity);
uint64_t coffee_usb_clock_ms(void);
void coffee_usb_poll(void);
void coffee_usb_yield(void);
void coffee_usb_pause(void);

typedef struct {
    uint64_t bytes_read;
    uint32_t poll_count;
    uint32_t yield_count;
} coffee_usb_bulk_read_stats_t;

size_t coffee_usb_bulk_read(uint8_t *destination, uint32_t length,
                            uint32_t timeout_ms, bool update,
                            coffee_usb_bulk_read_stats_t *stats);

#ifdef __cplusplus
}
#endif

#endif
