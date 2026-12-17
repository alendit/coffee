#pragma once
#include <stdint.h>
#include <stdbool.h>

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

typedef struct { uint64_t opaque[65]; } coffee_receipts_t;

#ifdef __cplusplus
extern "C" {
#endif
uint32_t coffee_command_issue(coffee_receipts_t *, uint8_t direction,
                               uint8_t length, uint64_t now);
void coffee_command_submitted(coffee_receipts_t *, uint32_t id, bool sent,
                              coffee_command_receipt_t *out);
uint8_t coffee_command_finish(coffee_receipts_t *, uint32_t id, uint8_t result,
                              uint16_t enqueued, uint64_t time);
void coffee_command_read(const coffee_receipts_t *, uint32_t id,
                         coffee_command_receipt_t *out);
void coffee_commands_clear(coffee_receipts_t *);
#ifdef __cplusplus
}
#endif
