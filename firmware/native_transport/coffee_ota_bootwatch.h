#ifndef COFFEE_OTA_BOOTWATCH_H
#define COFFEE_OTA_BOOTWATCH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void coffee_ota_watchdog_start(void);
void coffee_usb_ota_poc_test_hold_if_requested(void);
bool coffee_ota_watchdog_trial_active(void);
uint64_t coffee_usb_ota_poc_main_boot_elapsed_us(void);

#ifdef __cplusplus
}
#endif

#endif
