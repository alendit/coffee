#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "transport_core.h"

#define COFFEE_ISSUE_ACCEPTED 0
#define COFFEE_ISSUE_OWNED 3
#define COFFEE_ISSUE_NO_WORKER 4
#define COFFEE_ISSUE_NO_RECEIPT 5

// Detached binding value. The private ledger is only accessed with the
// existing transport state lock held. No slot pointer crosses a queue call.
typedef struct {
    uint32_t id;
    uint16_t requested;
    uint16_t enqueued;
    uint8_t state;
    uint8_t direction;
    uint8_t error;
    uint64_t queued_at_us;
    uint32_t queue_to_tx_fifo_us;
    bool queue_to_tx_fifo_valid;
} coffee_command_receipt_t;

#ifdef __cplusplus
extern "C" {
#endif
// On accepted work, id != 0 hands the caller a queue reservation.
// A full queue returns a completed busy receipt immediately with id == 0.
uint8_t coffee_command_begin(coffee_generated_admission_t *admission, uint8_t port,
    uint8_t length, uint64_t now, bool worker, uint8_t owned, bool cleanup,
    uint8_t limit, uint32_t *id, coffee_command_receipt_t *out);
#ifndef ESP_PLATFORM
uint32_t coffee_command_issue(uint8_t direction, uint8_t length, uint64_t now);
#endif
void coffee_command_submitted(uint32_t id, bool sent,
                              coffee_command_receipt_t *out);
uint8_t coffee_command_finish(uint32_t id, uint8_t result,
                              uint16_t enqueued, uint64_t time);
void coffee_command_read(uint32_t id,
                         coffee_command_receipt_t *out);
void coffee_commands_clear(void);
#ifdef __cplusplus
}
#endif
