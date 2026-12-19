#pragma once
#include "shot_store.h"

// Admission retains no queue borrow. The storage session owns SQLite
// handles across operations and releases them before its VFS lease.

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
