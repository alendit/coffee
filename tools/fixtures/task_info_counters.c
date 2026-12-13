/* Exercise the patched MicroPython binding with ESP32-width integer conversions. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef void *mp_obj_t;
typedef uint32_t mp_uint_t;
typedef uint64_t configRUN_TIME_COUNTER_TYPE;
typedef struct { mp_obj_t items[1]; } mp_obj_list_t;
typedef struct {
    mp_uint_t xHandle, eCurrentState, uxCurrentPriority, usStackHighWaterMark;
    const char *pcTaskName;
    uint64_t ulRunTimeCounter;
} TaskStatus_t;

#define CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS 1
#define TASK_TICKS ((UINT64_C(1) << 32) + 71)
#define TOTAL_TICKS ((UINT64_C(2) << 32) + 99)
#define MP_OBJ_TO_PTR(p) (p)
#define MP_OBJ_NEW_SMALL_INT(n) mp_obj_new_int_from_uint((n) & 0x3fffffff)
#define mp_const_none NULL
#define m_new(type, n) calloc((n), sizeof(type))
#define m_del(type, p, n) free(p)

static mp_obj_t mp_obj_new_int_from_ull(uint64_t n) {
    uint64_t *value = malloc(sizeof(*value));
    *value = n;
    return value;
}
static mp_obj_t mp_obj_new_int_from_uint(mp_uint_t n) { return mp_obj_new_int_from_ull(n); }
static mp_obj_t mp_obj_new_str(const char *s, size_t n) { return (mp_obj_t)s; }
static mp_obj_t mp_obj_new_list(size_t n, mp_obj_t *unused) { return calloc(n, sizeof(mp_obj_t)); }
static mp_obj_t mp_obj_new_tuple(size_t n, mp_obj_t *items) {
    return memcpy(malloc(n * sizeof(*items)), items, n * sizeof(*items));
}
static size_t uxTaskGetNumberOfTasks(void) { return 1; }
static size_t uxTaskGetSystemState(TaskStatus_t *tasks, size_t count, uint64_t *total) {
    assert(count >= 1);
    tasks[0].pcTaskName = "brew";
    tasks[0].ulRunTimeCounter = TASK_TICKS;
    *total = TOTAL_TICKS;
    return 1;
}

#include "task_info.inc"

int main(void) {
    mp_obj_t *result = esp32_idf_task_info();
    mp_obj_list_t *tasks = result[1];
    mp_obj_t *task = tasks->items[0];
    assert(*(uint64_t *)result[0] == TOTAL_TICKS);
    assert(*(uint64_t *)task[4] == TASK_TICKS);
    free(result[0]);
    for (size_t i = 0; i < 7; i++) {
        if (i != 1) free(task[i]);
    }
    free(task);
    free(tasks);
    free(result);
}
