#ifndef COFFEE_OTA_BOOTWATCH_H
#define COFFEE_OTA_BOOTWATCH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_WATCH_CLOCK 0U
#define COFFEE_WATCH_PENDING 1U
#define COFFEE_WATCH_CREATE 2U
#define COFFEE_WATCH_DELETE 3U
#define COFFEE_WATCH_WAIT 4U
#define COFFEE_WATCH_RECORD 5U
#define COFFEE_WATCH_RESTART 6U
#define COFFEE_WATCH_REFUSE 7U

uint64_t coffee_watch_io(uint8_t op, uint32_t value, uint32_t limit);
void coffee_watch_task(void *argument);
void coffee_watch_trial(bool recorded);
uint64_t coffee_watch_elapsed(uint64_t now);
void coffee_ota_watchdog_start(void);
void coffee_usb_ota_poc_test_hold_if_requested(void);
bool coffee_ota_watchdog_trial_active(void);
uint64_t coffee_usb_ota_poc_main_boot_elapsed_us(void);

#ifdef __cplusplus
}
#endif

#endif
