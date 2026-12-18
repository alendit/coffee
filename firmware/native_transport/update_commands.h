#pragma once

#include "data_plane.h"
#include "ota_display.h"

constexpr uint8_t kOtaIdle = coffee_ota_display::kIdle;
constexpr uint8_t kOtaQueued = coffee_ota_display::kQueued;
constexpr uint8_t kOtaReceiving = coffee_ota_display::kReceiving;
constexpr uint8_t kOtaVerifying = coffee_ota_display::kVerifying;
constexpr uint8_t kOtaStaged = coffee_ota_display::kStaged;
constexpr uint8_t kOtaActivating = coffee_ota_display::kActivating;
constexpr uint8_t kOtaRebooting = coffee_ota_display::kRebooting;
constexpr uint8_t kOtaFailed = coffee_ota_display::kFailed;
constexpr uint8_t kOtaConfirmed = coffee_ota_display::kConfirmed;
constexpr uint8_t kOtaCommandBegin = 1;
constexpr uint8_t kOtaCommandComplete = 3;
constexpr uint8_t kOtaCommandActivate = 4;
constexpr uint8_t kOtaCommandConfirm = 5;
constexpr uint8_t kOtaCommandStream = 6;
constexpr uint8_t kOtaCommandCandidateRestore = 7;
constexpr uint8_t kOtaCommandPocProvision = 8;
constexpr uint8_t kOtaCommandPocActivate = 9;
constexpr uint8_t kOtaCommandPocReceiveBegin = 10;
constexpr uint8_t kOtaCommandPocReceiveWrite = 11;
constexpr uint8_t kOtaCommandPocReceiveFinish = 12;
constexpr uint8_t kOtaCommandPocReceiveAbort = 13;
constexpr uint8_t kOtaCommandPocReceiveHttpStream = 14;
static_assert(COFFEE_USB_OTA_POC_BLOCK_BYTES == 8192, "USB staging block size");

// Both backends use this detached queue descriptor. A lease identifies
// the USB block. Its address never travels in the queue.
typedef struct {
    uint32_t job_id;
    uint32_t size_bytes;
    uint32_t offset;
    uint32_t length;
    int32_t socket_fd;
    uint16_t prefix_length;
    uint8_t kind;
    uint8_t poc_target_slot;
    bool machine_off;
    bool poc_http;
    bool fail_candidate_boot;
    uint32_t poc_lease;
    uint32_t expected_generation;
    char transaction_id[COFFEE_OTA_ID_BYTES];
    char sha256[COFFEE_OTA_ID_BYTES];
    char release_id[COFFEE_OTA_ID_BYTES];
} coffee_update_request_t;

// Owner operations require the data-plane lock. ID decoding and the
// detached dual-slot projection run outside it. No public
// snapshot or queued request contains a pointer into the update owner.
extern "C" {
bool coffee_update_id(const char *id, char *out);
void coffee_update_present(const char *id);
bool coffee_update_waiting(const char *id, uint32_t elapsed, uint32_t timeout);
bool coffee_update_status(const char *id, coffee_ota_upload_status_t *out);
void coffee_update_state(uint8_t state, const char *error);
bool coffee_update_dual_status(const coffee_usb_ota_poc_record_t *record,
    const char *id, const coffee_usb_ota_poc_upload_t *receiving, uint32_t durable,
    bool failed, coffee_ota_upload_status_t *out);
static_assert(sizeof(coffee_usb_ota_poc_lookup_t) == sizeof(int32_t), "slot lookup width");
static_assert(COFFEE_USB_OTA_POC_LOOKUP_ABSENT == 0 &&
              COFFEE_USB_OTA_POC_LOOKUP_PRESENT == 1 &&
              COFFEE_USB_OTA_POC_LOOKUP_ERROR == -1 &&
              COFFEE_USB_OTA_POC_LOOKUP_CORRUPT == -2, "slot lookup codes");
void coffee_update_loaded(coffee_usb_ota_poc_lookup_t lookup,
                          const coffee_usb_ota_poc_record_t *record);
coffee_usb_ota_poc_lookup_t coffee_update_slots(coffee_usb_ota_poc_record_t *out);
// Only the storage task may dispatch a request. No lock is held on entry.
// Supply a separate writable storage-turn arena of at least one slot record.
bool coffee_receive_execute(const coffee_update_request_t *request, bool mounted,
                            uint8_t *scratch);
bool coffee_receive_confirmed(const coffee_usb_ota_poc_record_t *record);
bool coffee_receive_reserve(const coffee_update_request_t *req);
bool coffee_receive_claim(coffee_update_request_t *req, uint8_t *block);
void coffee_receive_refused(const coffee_update_request_t *req);
uint8_t coffee_receive_poll(coffee_update_request_t *req, uint64_t wait,
    coffee_usb_ota_poc_receive_stats_t *stats, coffee_usb_ota_poc_record_t *out);
uint32_t coffee_receive_http(const char *id, bool abort);
bool coffee_receive_stream(coffee_update_request_t *req);
void coffee_receive_synced(uint32_t lease, bool failed);
bool coffee_receive_snapshot(coffee_usb_ota_poc_upload_t *upload, uint32_t *durable, bool *failed);
bool coffee_update_admit(coffee_update_request_t *request,
                         uint64_t now, uint64_t last_activity);
void coffee_update_delivered(const coffee_update_request_t *request, bool sent);
bool coffee_update_current(const coffee_update_request_t *request);
void coffee_update_restored(const coffee_update_request_t *request);
void coffee_update_opened(bool existing);
void coffee_update_wrote(uint64_t elapsed);
void coffee_update_synced(const coffee_update_request_t *request, const char *error);
void coffee_update_journal(const coffee_ota_record_t *record, bool loaded);
void coffee_update_activating(const coffee_update_request_t *request);
#ifndef ESP_PLATFORM
void coffee_update_reset();
bool coffee_update_busy();
bool coffee_update_streaming();
bool coffee_update_usb_stream(bool in_use);
#endif
}
