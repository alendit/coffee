#pragma once
#include <stdint.h>

// Terminal receipts, requests and individual synchronous board operations.
#define COFFEE_CLIENT_ATTACHED 0U
#define COFFEE_CLIENT_BOOT_FAILED 1U
#define COFFEE_CLIENT_PROFILE_MISMATCH 2U
#define COFFEE_CLIENT_START_FAILED 3U
#define COFFEE_CLIENT_DETACHED 4U
#define COFFEE_CLIENT_DENIED 5U
#define COFFEE_CLIENT_ATTACH 6U
#define COFFEE_CLIENT_DETACH 7U
#define COFFEE_CLIENT_CAPTURE 8U
#define COFFEE_CLIENT_SET_ID 9U
#define COFFEE_CLIENT_INSTALL 10U
#define COFFEE_CLIENT_BEGIN_RUN 11U
#define COFFEE_CLIENT_START_DATA 12U
#define COFFEE_CLIENT_START_BREW 13U
#define COFFEE_CLIENT_UNINSTALL 14U
#define COFFEE_CLIENT_CANCEL_RUN 15U
#define COFFEE_CLIENT_ROLLBACK_ID 16U
#define COFFEE_CLIENT_WITHDRAW 17U
#define COFFEE_CLIENT_INVALIDATE 18U
#define COFFEE_CLIENT_REVOKE 19U
#define COFFEE_CLIENT_RESET 20U
#define COFFEE_CLIENT_RELEASE 21U
#define COFFEE_CLIENT_SETTLE 22U
#define COFFEE_CLIENT_DRAIN 23U
#define COFFEE_CLIENT_CLEAR 24U
#define COFFEE_CLIENT_DROP_ID 25U

typedef struct {
    uint8_t id[65];
    uint8_t profile[65];
    uint8_t booted;
} coffee_client_view_t;

uint8_t coffee_client_begin(const coffee_client_view_t *, const char *, const char *);
uint8_t coffee_client_next(uint8_t, uint32_t);
