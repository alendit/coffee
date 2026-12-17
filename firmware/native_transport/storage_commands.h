#pragma once
#include "shot_store.h"

// Admission retains no queue borrow. The storage session owns SQLite
// handles across operations and releases them before its VFS lease.

// A dequeued shot has exactly one continuation after successful storage.
#define COFFEE_SQL_RECORD_ONLY 0U
#define COFFEE_SQL_PUBLISH_HISTORY 1U
#define COFFEE_SQL_RECOVER_LOSS 2U
#define COFFEE_SQL_SCHEDULE_FIT 3U

#define COFFEE_DB_INVALIDATE 13U

// Synchronous requests and the individual SQLite operations they can produce.
#define COFFEE_DB_BATCH 24U
#define COFFEE_DB_FLUSH 25U
#define COFFEE_DB_BEGIN 26U
#define COFFEE_DB_COMMIT 27U
#define COFFEE_DB_ABORT 28U
#define COFFEE_DB_ABORT_BATCH 29U
#define COFFEE_DB_ABORT_FINAL 30U
#define COFFEE_DB_REQUEST 31U
#define COFFEE_DB_OPEN_BATCH 32U
#define COFFEE_DB_OPEN_WRITE 33U
#define COFFEE_DB_COMMIT_BATCH 34U
#define COFFEE_DB_COMMIT_WRITE 35U
#define COFFEE_DB_UNDO 36U
#define COFFEE_DB_DONE 37U

#ifdef __cplusplus
extern "C" uint8_t coffee_storage_route(
    const coffee_shot_event_t *event, const coffee_shot_loss_t *loss);
#endif
