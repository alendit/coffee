#ifndef COFFEE_USB_OTA_POC_NVS_H
#define COFFEE_USB_OTA_POC_NVS_H

#include "usb_ota_poc.h"

#ifdef __cplusplus
extern "C" {
#endif

coffee_usb_ota_poc_lookup_t coffee_usb_ota_poc_nvs_load(
    coffee_usb_ota_poc_record_t *record);
bool coffee_usb_ota_poc_nvs_persist(
    const coffee_usb_ota_poc_record_t *record);
bool coffee_usb_ota_poc_nvs_diagnostic_write(const char *key,
                                             uint64_t value);
bool coffee_usb_ota_poc_nvs_recovery_profile_write(
    const coffee_usb_ota_poc_recovery_profile_t *profile);
void coffee_usb_ota_poc_nvs_diagnostics_read(
    coffee_usb_ota_poc_diagnostics_t *diagnostics);

#ifdef __cplusplus
}
#endif

#endif
