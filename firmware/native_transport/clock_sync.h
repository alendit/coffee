#ifndef COFFEE_CLOCK_SYNC_H
#define COFFEE_CLOCK_SYNC_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define COFFEE_CLOCK_SYNC_STATUS_RUNNING       (1u << 0)
#define COFFEE_CLOCK_SYNC_STATUS_SYNCHRONIZED  (1u << 1)

esp_err_t coffee_clock_sync_set_connected(bool connected);
uint8_t coffee_clock_sync_status(void);

#endif
