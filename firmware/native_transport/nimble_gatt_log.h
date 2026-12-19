// Forced into the pinned GATT client translation unit only. Its INFO
// logger formats the UUID with sprintf even when logging is compiled out.
// The link check rejects any remaining route to the formatter.
#pragma once
#include "host/ble_uuid.h"
#if LOG_LOCAL_LEVEL != 0
#error "Only omit UUID formatting when the GATT logger is disabled"
#endif
#define ble_uuid_to_str(uuid, buf) ((void)(uuid), (buf)[0] = '\0')
