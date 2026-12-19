#ifndef COFFEE_USB_WIRE_H
#define COFFEE_USB_WIRE_H

#include "coffee_usb_bulk_read.h"
#include "usb_ota_poc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_WIRE_OK 0U
#define COFFEE_WIRE_START_FAILED 1U
#define COFFEE_WIRE_READY_FAILED 2U
#define COFFEE_WIRE_TIMEOUT 3U
#define COFFEE_WIRE_WRITE_FAILED 4U
#define COFFEE_WIRE_ACK_FAILED 5U
#define COFFEE_WIRE_FINISH_FAILED 6U
#define COFFEE_WIRE_CDC_CONNECTED 7U
#define COFFEE_WIRE_CDC_WRITE 8U
#define COFFEE_WIRE_CDC_FLUSH 9U
#define COFFEE_WIRE_CDC_POLL 10U
#define COFFEE_WIRE_SERIAL_CONNECTED 11U
#define COFFEE_WIRE_SERIAL_WRITE 12U
#define COFFEE_WIRE_PAUSE 13U
#define COFFEE_WIRE_READ 14U

typedef struct {
    uint64_t elapsed_us;
    coffee_usb_bulk_read_stats_t reads;
    uint32_t length;
    uint32_t offset;
    uint32_t timeout_ms;
    uint8_t event[128];
} coffee_usb_wire_io_t;

bool coffee_usb_cdc_connected(void);
uint32_t coffee_usb_cdc_write(const uint8_t *bytes, uint32_t length);
void coffee_usb_cdc_flush(void);
void coffee_usb_cdc_poll(void);
bool coffee_usb_serial_connected(void);
uint32_t coffee_usb_serial_write(const uint8_t *bytes, uint32_t length, uint32_t ms);

uint8_t coffee_usb_transfer(uint32_t size, const char *sha, const char *release,
                            bool fail_boot, coffee_usb_ota_poc_receive_stats_t *stats,
                            coffee_usb_ota_poc_record_t *record, uint64_t *elapsed_us);
#ifdef __cplusplus
}
#endif
#endif
