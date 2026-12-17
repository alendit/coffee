// The VFS and SQLite allocator are process-wide. Only their owning task
// may borrow a statement. A raw SQLite argument lives for one driver call.
extern "C" {
int coffee_db_open(void *, coffee_shot_store_t *, const char *, size_t);
void coffee_db_close(void *, coffee_shot_store_t *);
int coffee_db_changes(void *, coffee_shot_store_t *);
int coffee_db_extended_error(void *, coffee_shot_store_t *, int);
int coffee_db_failed(void *, coffee_shot_store_t *, const char *, int);
bool coffee_db_current(void *, const coffee_shot_store_t *);
int coffee_db_apply(void *, coffee_shot_store_t *, const coffee_shot_event_t *,
                    const coffee_shot_loss_t *);
int coffee_db_debug_owner(void *, coffee_shot_store_t *, const char *);
int coffee_db_transaction(void *, coffee_shot_store_t *, uint8_t, int);
int coffee_stmt_prepare(void *, coffee_shot_store_t *, const char *, uint32_t *);
int coffee_stmt_finalize(void *, uint32_t);
void coffee_stmt_recipe(void *, uint32_t, int, coffee_shot_recipe_t *);
int coffee_stmt_step(void *, uint32_t);
int coffee_stmt_reset(void *, uint32_t);
int coffee_stmt_clear_bindings(void *, uint32_t);
int coffee_stmt_bind_null(void *, uint32_t, int column);
int coffee_stmt_bind_int(void *, uint32_t, int column, int value);
int coffee_stmt_bind_int64(void *, uint32_t, int column, sqlite3_int64 value);
int coffee_stmt_bind_double(void *, uint32_t, int column, double value);
int coffee_stmt_bind_blob(void *, uint32_t, int column, const void *value, int length, sqlite3_destructor_type destructor);
int coffee_stmt_bind_text(void *, uint32_t, int column, const char *value, int length, sqlite3_destructor_type destructor);
sqlite3_int64 coffee_stmt_column_int64(void *, uint32_t, int column);
int coffee_stmt_column_int(void *, uint32_t, int column);
int coffee_stmt_column_type(void *, uint32_t, int column);
const unsigned char * coffee_stmt_column_text(void *, uint32_t, int column);
double coffee_stmt_column_double(void *, uint32_t, int column);
const void * coffee_stmt_column_blob(void *, uint32_t, int column);
int coffee_stmt_column_bytes(void *, uint32_t, int column);
}

static_assert(offsetof(coffee_shot_recipe_input_t, profile) ==
    ((offsetof(coffee_shot_recipe_input_t, pressurized_bloom_duration_s) + sizeof(float) +
      alignof(void *) - 1) & ~(alignof(void *) - 1)), "recipe fields prefix");
extern "C" void *storage_task_id() {
#if defined(ESP_PLATFORM)
    return xTaskGetCurrentTaskHandle();
#else
    static thread_local uint8_t token;
    return &token;
#endif
}

class Statement {
    uint32_t ticket = 0;
public:
    Statement() = default;
    Statement(const Statement &) = delete;
    Statement &operator=(const Statement &) = delete;
    int prepare(coffee_shot_store_t *store, const char *sql) {
        return coffee_stmt_prepare(storage_task_id(), store, sql, &ticket);
    }
    void recipe(int first, coffee_shot_recipe_t *out) const {
        coffee_stmt_recipe(storage_task_id(), ticket, first, out);
    }
    bool installed() const { return ticket != 0; }
    int finalize() const { return coffee_stmt_finalize(storage_task_id(), ticket); }
    __attribute__((always_inline)) int step() const {
        return coffee_stmt_step(storage_task_id(), ticket);
    }
    __attribute__((always_inline)) int reset() const {
        return coffee_stmt_reset(storage_task_id(), ticket);
    }
    __attribute__((always_inline)) int clear_bindings() const {
        return coffee_stmt_clear_bindings(storage_task_id(), ticket);
    }
    __attribute__((always_inline)) int bind_null(int column) const {
        return coffee_stmt_bind_null(storage_task_id(), ticket, column);
    }
    __attribute__((always_inline)) int bind_int(int column, int value) const {
        return coffee_stmt_bind_int(storage_task_id(), ticket, column, value);
    }
    __attribute__((always_inline)) int bind_int64(int column, sqlite3_int64 value) const {
        return coffee_stmt_bind_int64(storage_task_id(), ticket, column, value);
    }
    __attribute__((always_inline)) int bind_double(int column, double value) const {
        return coffee_stmt_bind_double(storage_task_id(), ticket, column, value);
    }
    __attribute__((always_inline)) int bind_blob(int column, const void *value, int length, sqlite3_destructor_type destructor) const {
        return coffee_stmt_bind_blob(storage_task_id(), ticket, column, value, length, destructor);
    }
    __attribute__((always_inline)) int bind_text(int column, const char *value, int length, sqlite3_destructor_type destructor) const {
        return coffee_stmt_bind_text(storage_task_id(), ticket, column, value, length, destructor);
    }
    __attribute__((always_inline)) sqlite3_int64 column_int64(int column) const {
        return coffee_stmt_column_int64(storage_task_id(), ticket, column);
    }
    __attribute__((always_inline)) int column_int(int column) const {
        return coffee_stmt_column_int(storage_task_id(), ticket, column);
    }
    __attribute__((always_inline)) int column_type(int column) const {
        return coffee_stmt_column_type(storage_task_id(), ticket, column);
    }
    __attribute__((always_inline)) const unsigned char * column_text(int column) const {
        return coffee_stmt_column_text(storage_task_id(), ticket, column);
    }
    __attribute__((always_inline)) double column_double(int column) const {
        return coffee_stmt_column_double(storage_task_id(), ticket, column);
    }
    __attribute__((always_inline)) const void * column_blob(int column) const {
        return coffee_stmt_column_blob(storage_task_id(), ticket, column);
    }
    __attribute__((always_inline)) int column_bytes(int column) const {
        return coffee_stmt_column_bytes(storage_task_id(), ticket, column);
    }
};
