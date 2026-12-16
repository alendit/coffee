#pragma once

#include "data_plane.h"
#include "ota_journal.h"
#include "storage_commands.h"
#include <new>

struct OtaCommand {
    uint32_t job_id;
    uint32_t size_bytes;
    uint32_t offset;
    uint32_t length;
    int socket_fd;
    uint16_t prefix_length;
    uint8_t kind;
    uint8_t poc_target_slot;
    bool machine_off;
    bool poc_http;
    uint32_t expected_generation;
    char transaction_id[COFFEE_OTA_ID_BYTES];
    char sha256[COFFEE_OTA_ID_BYTES];
    char release_id[COFFEE_OTA_ID_BYTES];
    uint8_t *poc_buffer;
    uint32_t poc_lease;
    bool fail_candidate_boot;
};
static_assert(sizeof(OtaCommand) <= 256, "OTA queue descriptors must stay off large stack frames");

// Activation, candidate scanning and capture JSONL writes are serialized.
// A temperature fit can span several turns, so it cannot share this workspace.
constexpr size_t kStorageIoBufferBytes = 2048;

struct ActivationScratch {
    coffee_ota_record_t record;
    char transaction_id[65], candidate_sha[65], candidate_release[65];
    char candidate_path[160], backup_path[160], backup_temp[168];
    char candidate_digest[65], backup_digest[65], error[64];
};
static_assert(sizeof(ActivationScratch) <= kStorageIoBufferBytes, "activation workspace");

struct StorageFiles {
    OtaCommand ota;
    StorageJournal journal;
    // A turn handles either a capture, OTA, query, or a shot plus its
    // detached loss snapshot. Fitting lives outside this arena across turns.
    alignas(ActivationScratch) alignas(coffee_shot_request_t)
    alignas(coffee_shot_event_t) alignas(coffee_shot_loss_t)
    uint8_t bytes[kStorageIoBufferBytes];

    static constexpr size_t alignment = alignof(coffee_shot_loss_t);
    static constexpr size_t loss_offset =
        (sizeof(coffee_shot_event_t) + alignment - 1) / alignment * alignment;
    static_assert(loss_offset + sizeof(coffee_shot_loss_t) <= sizeof(bytes),
                  "event and loss must not overlap");
    static_assert(sizeof(coffee_shot_request_t) <= sizeof(bytes), "request workspace");

    // Queue copies initialize the whole entry before its first read.
    coffee_shot_event_t &event_slot() {
        return *new (bytes) coffee_shot_event_t;
    }
    coffee_shot_loss_t &loss_slot() {
        return *new (bytes + loss_offset) coffee_shot_loss_t;
    }
    coffee_shot_request_t &request_slot() {
        return *new (bytes) coffee_shot_request_t;
    }

    StorageFiles() = default;
    StorageFiles(const StorageFiles &) = delete;
    StorageFiles &operator=(const StorageFiles &) = delete;
};


// Passed once to the storage task. Queries, recipe loads and close fitting
// run serially and reuse the same PSRAM slot. JSON is a separate allocation
// so neither allocation needs a contiguous block large enough for both.
struct ShotStorage {
    StorageFiles files;
    coffee_shot_store_t db;
    uint64_t retry_at_us;
    char *json;
    bool fit_pending;
    static constexpr unsigned delay_candidates = 31;
    static constexpr unsigned fit_page_rows = 64;
    union {
        coffee_shot_review_t review;
        struct {
            coffee_shot_recipe_t recipe;
            coffee_profile_program_t program;
        } selection;
        coffee_shot_recipe_page_t recipe_page;
        coffee_shot_record_t shot;
        coffee_shot_page_t shot_page;
        coffee_shot_statistics_page_t shot_statistics_page;
        coffee_shot_sample_page_t sample_page;
        coffee_shot_scale_page_t scale_page;
        coffee_shot_pressure_page_t pressure_page;
        coffee_pump_flow_debug_page_t flow_debug_page;
        coffee_stop_learning_state_t stop_learning;
        coffee_temperature_learning_state_t temperature_learning;
        struct {
            coffee_shot_start_t start;
            uint8_t close_reason;
            uint32_t next_index;
            // The final slot evaluates a potentially off-grid prior delay.
            coffee_temperature_model_fit_workspace_t trials[delay_candidates + 1];
            coffee_shot_thermal_record_t rows[fit_page_rows];
            coffee_temperature_model_fit_t fit;
            coffee_temperature_model_fit_t best;
            coffee_temperature_model_fit_t candidate;
            coffee_temperature_learning_state_t learned;
            coffee_temperature_learning_state_t prior;
            coffee_shot_record_t detail;
        } temperature_fit;
    } query;

    int read_selection() {
        auto &selected = query.selection;
        const int rc = coffee_shot_store_selected_recipe(&db, &selected.recipe);
        return rc == 0 ? coffee_shot_store_recipe_program(
            &db, &selected.recipe, &selected.program) : rc;
    }
};
