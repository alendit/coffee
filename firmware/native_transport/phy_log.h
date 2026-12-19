// The pinned driver formats these two INFO messages even at level NONE.
// Avoid entering newlib through sprintf or vsnprintf on the radio stack.
#pragma once
#if !defined(LOG_LOCAL_LEVEL) || LOG_LOCAL_LEVEL != 0
#error "PHY formatting may only be omitted with logging off"
#endif
#if defined(COFFEE_LOG_PHY_INIT)
#include "esp_phy_init.h"
#define get_phy_version_str() ((char *)"")
#elif defined(COFFEE_LOG_LIB_PRINTF)
#include <stdio.h>
// Return the actual length of the empty output. In particular lib_printf
// cannot trim beyond the buffer using a would-have-written length.
#define vsnprintf(dest, capacity, fmt, ap) ((void)(fmt), (void)(ap), (dest)[0] = '\0', 0)
#else
#error "Unknown PHY source"
#endif
