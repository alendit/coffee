#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
// Stop or publish a nonzero worker fault. Called outside both locks.
void coffee_uart_stop_workers(uint8_t code);
void coffee_uart_wake_stop(bool fault);
// Caller holds the UART state lock. Only the supervisor resets and
// commits. Zero means no active generation or a cancelled start.
uint32_t coffee_uart_run_reset_locked(void);
#ifndef ESP_PLATFORM
uint32_t coffee_uart_run_stop_locked(uint8_t fault);
uint32_t coffee_uart_run_commit_locked(void);
uint32_t coffee_uart_run_active_locked(void);
#endif
uint32_t coffee_uart_run_generation_locked(void);
uint8_t coffee_uart_run_flags_locked(void);
uint8_t coffee_uart_run_fault_locked(void);
#ifdef __cplusplus
}
#endif
