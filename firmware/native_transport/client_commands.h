#pragma once
#include <stdbool.h>
#include <stdint.h>

// Terminal receipts, requests and individual synchronous board operations.
#define COFFEE_CLIENT_ATTACHED 0U
#define COFFEE_CLIENT_BOOT_FAILED 1U
#define COFFEE_CLIENT_PROFILE_MISMATCH 2U
#define COFFEE_CLIENT_START_FAILED 3U
#define COFFEE_CLIENT_DETACHED 4U
#define COFFEE_CLIENT_DENIED 5U
#define COFFEE_CLIENT_CAPTURE 8U
#define COFFEE_CLIENT_SET_ID 9U
#define COFFEE_CLIENT_INSTALL 10U
#define COFFEE_CLIENT_BEGIN_RUN 11U
#define COFFEE_CLIENT_START_DATA 12U
#define COFFEE_CLIENT_START_BREW 13U
#define COFFEE_CLIENT_CANCEL_RUN 15U
#define COFFEE_CLIENT_ROLLBACK_ID 16U
#define COFFEE_CLIENT_INVALIDATE 18U
#define COFFEE_CLIENT_REVOKE 19U
#define COFFEE_CLIENT_RESET 20U
#define COFFEE_CLIENT_RELEASE 21U
#define COFFEE_CLIENT_SETTLE 22U
#define COFFEE_CLIENT_DRAIN 23U
#define COFFEE_CLIENT_CLEAR 24U
#define COFFEE_CLIENT_DROP_ID 25U

// IDs are initialized fixed arrays, including their terminating NUL.
// Every coffee_client_* operation runs under the UART state lock.
uint8_t coffee_client_begin(bool booted, const char profile[65],
                            const char id[65], const char expected_profile[65]);
uint8_t coffee_client_detach(bool booted);
uint8_t coffee_client_next(uint8_t op, uint32_t receipt);
bool coffee_client_present(void);
bool coffee_client_retry(bool booted, uint32_t state, const char profile[65],
                         const char id[65], const char expected[65]);
bool coffee_session_id_valid(const char session[64]);
bool coffee_client_may_open(const char session[64], const char profile[65],
                            const char id[65], const char expected[65]);
void coffee_client_opened(const char session[64]);
bool coffee_client_running(uint8_t lifecycle, bool committed, bool stopping, uint8_t fault);
void coffee_client_snapshot(char id[65]);
