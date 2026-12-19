#ifndef COFFEE_BOOKOO_SCALE_DISCOVERY_H
#define COFFEE_BOOKOO_SCALE_DISCOVERY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Include after the platform BLE address definition. owner_mux protects
// the lifecycle and discovery together. No function keeps an argument.
#define COFFEE_BLE_MAX_CANDIDATES 8U
#define COFFEE_BLE_NAME_BYTES 24U
typedef struct {
    uint8_t address_type;
    uint8_t address[6];
    int8_t rssi;
    bool has_service;
    char name[COFFEE_BLE_NAME_BYTES];
} scale_candidate_t;
_Static_assert(sizeof(ble_addr_t) == 7 && offsetof(ble_addr_t, type) == 0 &&
    offsetof(ble_addr_t, val) == 1, "NimBLE peer layout");
_Static_assert(sizeof(scale_candidate_t) == 33, "scan row layout");

enum { SCALE_IDLE, SCALE_SCAN, SCALE_CONNECT, SCALE_STOP_SCAN, SCALE_STOP_SELECT };
bool coffee_scale_configure_locked(const ble_addr_t *peer);
bool coffee_scale_selected_locked(ble_addr_t *out);
// Both outputs are zero when no peer is attached.
bool coffee_scale_peer_locked(uint8_t *type, uint8_t address[6]);
#ifndef __XTENSA__
void coffee_scale_dial_started_locked(uint32_t generation, const ble_addr_t *peer);
#endif
uint8_t coffee_scale_candidates_locked(scale_candidate_t out[COFFEE_BLE_MAX_CANDIDATES],
    uint32_t *generation);
bool coffee_scale_reserve_scan_locked(void);
bool coffee_scale_reserve_selection_locked(uint8_t id, uint32_t generation,
    scale_candidate_t *out);
void coffee_scale_submitted_locked(bool accepted);
#ifndef __XTENSA__
bool coffee_scale_manual_queued_locked(void);
#endif
#ifndef __XTENSA__
uint8_t coffee_scale_next_discovery_locked(uint64_t now, ble_addr_t *target);
#endif
#ifndef __XTENSA__
bool coffee_scale_waiting_locked(void);
uint8_t coffee_scale_resume_locked(uint64_t now, ble_addr_t *target);
#endif
#ifndef __XTENSA__
uint32_t coffee_scale_scan_begin_locked(int32_t *duration_ms);
#endif
bool coffee_scale_scan_observe_locked(uint32_t generation, const scale_candidate_t *candidate);
#ifndef __XTENSA__
void coffee_scale_scan_error_locked(int error, uint64_t now);
#endif
#ifndef __XTENSA__
bool coffee_scale_scan_finish_locked(uint32_t generation, int error, uint64_t now,
    ble_addr_t *target);
#endif

#endif
