#pragma once

// Force-included only for ESP-IDF 5.5.5 vfs_fat.c. Joining the drive
// prefix and path must not enter the general-purpose stdio formatter.
// Check the literal and arity at *each* call, including directory reads.
#include <stdio.h>
#include "coffee_text.h"

#define snprintf(output, capacity, format, ...) \
    __extension__ ({ \
        const char *const parts[] = {__VA_ARGS__, ""}; \
        _Static_assert((sizeof(parts) / sizeof(*parts) == 2 && \
                        __builtin_strcmp(format, "/%s") == 0) || \
                       (sizeof(parts) / sizeof(*parts) == 3 && \
                        (__builtin_strcmp(format, "%s%s") == 0 || \
                         __builtin_strcmp(format, "%s/%s") == 0)), \
                       "unexpected IDF FAT path format"); \
        (int)coffee_text_join(output, capacity, \
            (format)[0] == '/' ? "/" : parts[0], \
            (format)[2] == '/' ? "/" : "", \
            (format)[0] == '/' ? parts[0] : parts[1]); \
    })
