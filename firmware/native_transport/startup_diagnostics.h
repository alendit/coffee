#ifndef COFFEE_STARTUP_DIAGNOSTICS_H
#define COFFEE_STARTUP_DIAGNOSTICS_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// A failed optional diagnostic write must never fail controller startup.
bool coffee_startup_diagnostics_begin(void);
void coffee_startup_diagnostics_begin_early(void);
bool coffee_startup_diagnostics_compile_enter(const char *filename);
void coffee_startup_diagnostics_compile_return(const char *filename);
void coffee_startup_diagnostics_release_payload_cold(void);
void coffee_startup_diagnostics_checkpoint(const char *stage,
                                           const char *task,
                                           const char *stage_status,
                                           const char *error);
// Single-use boot stages only. All arguments must refer to string
// literals. Capture the caller's stack margin now, persist at the next
// checkpoint on the startup writer. Never keep a worker task handle.
void coffee_startup_diagnostics_worker(const char *stage, const char *task,
                                       const char *stage_status, const char *error);
void coffee_startup_diagnostics_flush(void);
void coffee_startup_diagnostics_started(void);
void coffee_startup_diagnostics_fail(const char *stage, const char *task,
                                     const char *error);
void coffee_startup_diagnostics_confirmed(void);

#ifdef __cplusplus
}
#endif

#endif
