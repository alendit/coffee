#pragma once

#include "transport_core.h"

// Cold boot reads the same LittleFS file Python will later hash on attach.
// Neither the file nor the VM owns pointers in the admitted configuration.
bool coffee_machine_profile_load(coffee_uart_config_t ports[2], char revision[65]);
