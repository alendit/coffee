#pragma once

#include "transport_core.h"

// Decode exactly size bytes. No NUL terminator is required.
bool coffee_machine_profile_decode(const uint8_t *bytes, size_t size, coffee_uart_config_t ports[2]);

// Cold boot reads the same LittleFS file Python will later hash on attach.
// Neither the file nor the VM owns pointers in the admitted configuration.
bool coffee_machine_profile_load(coffee_uart_config_t ports[2], char revision[65]);
