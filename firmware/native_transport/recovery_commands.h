#pragma once
#include <stdint.h>

// Initial state is all-zero. Only the Rust owner advances this ticket.
typedef struct { uint8_t opaque; } coffee_recovery_boot_t;
uint8_t coffee_recovery_step(coffee_recovery_boot_t *boot, int32_t receipt);

#define COFFEE_RECOVERY_CONSOLE 1U
#define COFFEE_RECOVERY_INSPECT_SELF 2U
#define COFFEE_RECOVERY_CONFIRM_SELF 3U
#define COFFEE_RECOVERY_CHECK_LAYOUT 4U
#define COFFEE_RECOVERY_POWER 5U
#define COFFEE_RECOVERY_RELEASE_LCD 6U
#define COFFEE_RECOVERY_MOUNT 7U
#define COFFEE_RECOVERY_AUTHORITY 8U
#define COFFEE_RECOVERY_USB 9U
#define COFFEE_RECOVERY_TRANSACTION 12U
#define COFFEE_RECOVERY_REBOOT 13U
#define COFFEE_RECOVERY_ALREADY_DONE 14U
#define COFFEE_RECOVERY_MAIN_PENDING 15U
#define COFFEE_RECOVERY_TRANSACTION_ERROR 16U
#define COFFEE_RECOVERY_BAD_AUTHORITY 17U
#define COFFEE_RECOVERY_HALT 18U
