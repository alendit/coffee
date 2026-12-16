// The VFS and SQLite allocator are process-wide. Only their owning task
// may borrow a statement. A raw SQLite argument lives for one driver call.
extern "C" {
bool coffee_db_claim(void *, coffee_shot_store_t *);
void coffee_db_release(void *, coffee_shot_store_t *);
bool coffee_db_current(void *, const coffee_shot_store_t *);
bool coffee_db_attach(void *, coffee_shot_store_t *, uint8_t, void *);
void *coffee_db_resource(void *, coffee_shot_store_t *, uint8_t);
bool coffee_db_event(void *, coffee_shot_store_t *, uint8_t, int = 0);
uint8_t coffee_db_transaction(void *, coffee_shot_store_t *, uint8_t, uint8_t, int *, int, bool);
uint32_t coffee_db_register(void *, coffee_shot_store_t *, sqlite3_stmt *);
sqlite3_stmt *coffee_db_borrow(void *, uint32_t);
sqlite3_stmt *coffee_db_retire(void *, uint32_t);
}

void *storage_task_id() {
#if defined(ESP_PLATFORM)
    return xTaskGetCurrentTaskHandle();
#else
    static thread_local uint8_t token;
    return &token;
#endif
}

bool current(const coffee_shot_store_t *store) {
    return coffee_db_current(storage_task_id(), store);
}

class Statement {
    uint32_t ticket = 0;
    sqlite3_stmt *borrow() const {
        return coffee_db_borrow(storage_task_id(), ticket);
    }
public:
    Statement() = default;
    Statement(const Statement &) = delete;
    Statement &operator=(const Statement &) = delete;
    bool install(coffee_shot_store_t *store, sqlite3_stmt *prepared) {
        ticket = coffee_db_register(storage_task_id(), store, prepared);
        return ticket != 0;
    }
    int finalize() const {
        auto *stmt = coffee_db_retire(storage_task_id(), ticket);
        return stmt ? sqlite3_finalize(stmt) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int step() const {
        auto *stmt = borrow();
        return stmt ? sqlite3_step(stmt) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int reset() const {
        auto *stmt = borrow();
        return stmt ? sqlite3_reset(stmt) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int clear_bindings() const {
        auto *stmt = borrow();
        return stmt ? sqlite3_clear_bindings(stmt) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int bind_null(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_bind_null(stmt, column) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int bind_int(int column, int value) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_bind_int(stmt, column, value) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int bind_int64(int column, sqlite3_int64 value) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_bind_int64(stmt, column, value) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int bind_double(int column, double value) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_bind_double(stmt, column, value) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int bind_blob(int column, const void * value, int length, sqlite3_destructor_type destructor) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_bind_blob(stmt, column, value, length, destructor) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) int bind_text(int column, const char * value, int length, sqlite3_destructor_type destructor) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_bind_text(stmt, column, value, length, destructor) : SQLITE_MISUSE;
    }
    __attribute__((always_inline)) sqlite3_int64 column_int64(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_column_int64(stmt, column) : 0;
    }
    __attribute__((always_inline)) int column_int(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_column_int(stmt, column) : 0;
    }
    __attribute__((always_inline)) int column_type(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_column_type(stmt, column) : 0;
    }
    __attribute__((always_inline)) const unsigned char * column_text(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_column_text(stmt, column) : nullptr;
    }
    __attribute__((always_inline)) double column_double(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_column_double(stmt, column) : 0;
    }
    __attribute__((always_inline)) const void * column_blob(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_column_blob(stmt, column) : nullptr;
    }
    __attribute__((always_inline)) int column_bytes(int column) const {
        auto *stmt = borrow();
        return stmt ? sqlite3_column_bytes(stmt, column) : 0;
    }
};
