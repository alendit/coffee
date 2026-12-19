#pragma once

#include "data_plane.h"
#include "ota_transaction.h"
#include "storage_commands.h"
#include <new>

#include "update_commands.h"

using OtaCommand = coffee_update_request_t;
static_assert(sizeof(OtaCommand) <= 256, "OTA queue descriptors must stay off large stack frames");

// Activation, candidate scanning and capture JSONL writes are serialized.
// A temperature fit can span several turns, so it cannot share this workspace.
constexpr size_t kStorageIoBufferBytes = 2048;

struct StorageFiles {
    alignas(8) uint8_t update[COFFEE_UPDATE_WORK_BYTES];
    // The Rust writer survives turns. File operations never overlap a
    // shot query or activation on this task's two transient buffers.
    alignas(8) uint8_t capture[96];
    // A turn handles either a capture, OTA, query, or a shot plus its
    // detached loss snapshot. Fitting lives outside this arena across turns.
    alignas(8) alignas(coffee_shot_request_t)
    alignas(coffee_shot_event_t) alignas(coffee_shot_loss_t)
    uint8_t bytes[kStorageIoBufferBytes];

    static constexpr size_t alignment = alignof(coffee_shot_loss_t);
    static constexpr size_t loss_offset =
        (sizeof(coffee_shot_event_t) + alignment - 1) / alignment * alignment;
    static_assert(loss_offset + sizeof(coffee_shot_loss_t) <= sizeof(bytes),
                  "event and loss must not overlap");
    static_assert(sizeof(coffee_shot_request_t) <= sizeof(bytes), "request workspace");

#ifndef ESP_PLATFORM
    // Differential store fixtures publish one event directly.
    coffee_shot_loss_t &loss_slot() {
        return *new (bytes + loss_offset) coffee_shot_loss_t;
    }
#endif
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
    // Only the Rust worker can borrow a typed view of this arena.
    alignas(uint64_t) uint8_t query[COFFEE_SHOT_QUERY_BYTES];
};
