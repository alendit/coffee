#pragma once
#include <stdbool.h>
#include <stdint.h>

// Workspace attachment results shared with the binding.
#define COFFEE_CLIENT_ATTACHED 0U
#define COFFEE_CLIENT_BOOT_FAILED 1U
#define COFFEE_CLIENT_PROFILE_MISMATCH 2U
#define COFFEE_CLIENT_START_FAILED 3U
#define COFFEE_CLIENT_ATTACHED_BREW_CREATE_FAILED 4U
typedef uint8_t machine_attach_result_t;
enum {
    MACHINE_ATTACHED = COFFEE_CLIENT_ATTACHED,
    MACHINE_ATTACHED_BREW_CREATE_FAILED = COFFEE_CLIENT_ATTACHED_BREW_CREATE_FAILED,
    MACHINE_BOOT_FAILED = COFFEE_CLIENT_BOOT_FAILED,
    MACHINE_PROFILE_MISMATCH = COFFEE_CLIENT_PROFILE_MISMATCH,
    MACHINE_START_FAILED = COFFEE_CLIENT_START_FAILED,
};

// IDs are initialized fixed arrays, including their terminating NUL.
// Attach and detach acquire their own locks. The port stops admitting
// binding calls before detaching the one workspace.
machine_attach_result_t coffee_machine_attach(const char id[65], const char expected[65]);
bool coffee_machine_detach(void);

// Every coffee_client_* operation runs under the UART state lock.
bool coffee_client_present(void);
bool coffee_client_retry(bool booted, uint32_t state, const char profile[65],
                         const char id[65], const char expected[65]);
bool coffee_session_id_valid(const char session[64]);
bool coffee_client_may_open(const char session[64], const char profile[65],
                            const char id[65], const char expected[65]);
void coffee_client_opened(const char session[64]);
bool coffee_client_running(uint8_t lifecycle, bool committed, bool stopping, uint8_t fault);
void coffee_client_snapshot(char id[65]);
