#include "coffee_usb_wire.h"

typedef struct {
    uint64_t opaque[8];
} coffee_usb_session_t;

extern uint8_t coffee_usb_receive_open(coffee_usb_session_t *, coffee_usb_wire_io_t *,
                                       uint32_t, const char *, const char *, bool);
extern uint8_t coffee_usb_receive_next(coffee_usb_session_t *, coffee_usb_wire_io_t *,
                                       uint32_t, uint8_t **, coffee_usb_ota_poc_receive_stats_t *,
                                       coffee_usb_ota_poc_record_t *);

// Run VM and USB driver operations only between Rust calls.
uint8_t coffee_usb_transfer(uint32_t size, const char *sha, const char *release,
                            bool fail_boot, coffee_usb_ota_poc_receive_stats_t *stats,
                            coffee_usb_ota_poc_record_t *record, uint64_t *elapsed_us) {
    coffee_usb_session_t session;
    coffee_usb_wire_io_t io = {0};
    uint8_t *block = NULL;
    uint8_t action = coffee_usb_receive_open(&session, &io, size, sha, release,
                                              fail_boot);
    for (;;) {
        uint32_t value = 0;
        switch (action) {
            case COFFEE_WIRE_CDC_CONNECTED: value = coffee_usb_cdc_connected(); break;
            case COFFEE_WIRE_SERIAL_CONNECTED: value = coffee_usb_serial_connected(); break;
            case COFFEE_WIRE_CDC_WRITE:
                value = coffee_usb_cdc_write(io.event + io.offset, io.length - io.offset);
                break;
            case COFFEE_WIRE_SERIAL_WRITE:
                value = coffee_usb_serial_write(io.event + io.offset, io.length - io.offset,
                                                io.timeout_ms);
                break;
            case COFFEE_WIRE_CDC_FLUSH: coffee_usb_cdc_flush(); break;
            case COFFEE_WIRE_CDC_POLL: coffee_usb_cdc_poll(); break;
            case COFFEE_WIRE_PAUSE: coffee_usb_pause(); break;
            case COFFEE_WIRE_READ:
                value = coffee_usb_bulk_read(block, io.length, io.timeout_ms, true, &io.reads);
                break;
            default:
                *elapsed_us = io.elapsed_us;
                return action;
        }
        block = NULL;
        action = coffee_usb_receive_next(&session, &io, value, &block, stats, record);
    }
}
