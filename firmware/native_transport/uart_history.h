#pragma once
#include "control_core.h"

#ifdef __cplusplus
extern "C" {
#endif

void coffee_history_restore(void);
bool coffee_history_set(bool enabled, int32_t *error);
bool coffee_history_settings(int32_t *error);
void coffee_uart_record(unsigned direction, uint8_t origin, const uint8_t *bytes,
                        size_t length, size_t enqueued, uint64_t rx_us, uint64_t tx_us,
                        uint64_t wait_us, bool wait_measured, bool enqueue_measured,
                        uint8_t flags);
void coffee_uart_record_control(const coffee_control_event_t *event, size_t enqueued,
                                uint64_t tx_us, uint8_t flags);
#ifndef ESP_PLATFORM
uint32_t coffee_uart_capture_cutoff(void);
#endif
void coffee_uart_storage_queue_snapshot(uint32_t *depth, uint32_t *high, uint32_t *dropped);

#ifdef __cplusplus
}
#endif
