#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct {
    pthread_mutex_t guard;
    pthread_cond_t changed;
    bool available;
} host_binary_semaphore_t;
typedef host_binary_semaphore_t *SemaphoreHandle_t;
typedef struct { int unused; } StaticSemaphore_t;
static int host_semaphore_give(SemaphoreHandle_t handle);
static int host_binary_give(SemaphoreHandle_t handle);
#define xSemaphoreGive host_semaphore_give
#include "ports/esp32/mpthreadport.h"

typedef struct { int unused; } mp_obj_base_t;
typedef int mp_obj_type_t;
typedef uintptr_t mp_obj_t;
typedef uintptr_t mp_uint_t;

static mp_thread_mutex_t gil_mutex;
static int mp_thread_mutex_lock(mp_thread_mutex_t *mutex, int wait);
static void mp_thread_mutex_unlock(mp_thread_mutex_t *mutex);
static void mp_thread_mutex_init(mp_thread_mutex_t *mutex);

#if MICROPY_PY_THREAD_GIL
#define MP_THREAD_GIL_EXIT() mp_thread_mutex_unlock(&gil_mutex)
#define MP_THREAD_GIL_ENTER() ((void)mp_thread_mutex_lock(&gil_mutex, 1))
#else
#define MP_THREAD_GIL_EXIT() ((void)0)
#define MP_THREAD_GIL_ENTER() ((void)0)
#endif

#define MP_OBJ_TO_PTR(value) ((void *)(uintptr_t)(value))
#define mp_obj_malloc(type, type_object) \
    ((void)(type_object), (type *)calloc(1, sizeof(type)))
#define MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(name, min, max, fun) \
    const int name __attribute__((unused))
#define MP_DEFINE_CONST_FUN_OBJ_1(name, fun) \
    const int name __attribute__((unused))

static const mp_obj_t mp_const_false = 0;
static const mp_obj_t mp_const_true = 1;
static const mp_obj_t mp_const_none = 2;
static const int mp_type_RuntimeError = 0;
static _Thread_local bool inside_lock_api;
static atomic_int no_yield_gives;
static atomic_int yielding_user_unlocks;
static atomic_int lock_api_gil_exits;
static atomic_int blocking_user_attempts;
static pthread_mutex_t event_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t event_condition = PTHREAD_COND_INITIALIZER;
static int event_blocking_attempts;
static int event_worker_done;

#define MP_OBJ_TO_LOCK(lock) ((mp_obj_t)(uintptr_t)(lock))

static int mp_obj_get_int(mp_obj_t value) {
    return (int)(intptr_t)value;
}

static mp_obj_t mp_obj_new_bool(bool value) {
    return value ? mp_const_true : mp_const_false;
}

static void mp_raise_OSError(int error) __attribute__((noreturn));
static void mp_raise_OSError(int error) {
    fprintf(stderr, "unexpected OSError: %d\n", error);
    abort();
}

static void mp_raise_msg(const int *type, void *message) __attribute__((noreturn));
static void mp_raise_msg(const int *type, void *message) {
    (void)type;
    (void)message;
    fputs("unexpected lock release error\n", stderr);
    abort();
}

#include "py/modthread.c"

static void signal_blocking_attempt(void) {
    pthread_mutex_lock(&event_mutex);
    event_blocking_attempts += 1;
    pthread_cond_broadcast(&event_condition);
    pthread_mutex_unlock(&event_mutex);
}

static int wait_for_event(int *counter, int expected) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 3;
    pthread_mutex_lock(&event_mutex);
    while (*counter < expected) {
        int result = pthread_cond_timedwait(&event_condition, &event_mutex,
                                           &deadline);
        if (result == ETIMEDOUT) {
            pthread_mutex_unlock(&event_mutex);
            return 0;
        }
        assert(result == 0);
    }
    pthread_mutex_unlock(&event_mutex);
    return 1;
}

static void signal_worker_done(void) {
    pthread_mutex_lock(&event_mutex);
    event_worker_done += 1;
    pthread_cond_broadcast(&event_condition);
    pthread_mutex_unlock(&event_mutex);
}

static mp_obj_t call_acquire(mp_obj_thread_lock_t *lock, bool wait) {
    assert(mp_thread_mutex_lock(&gil_mutex, 1) == 1);
    mp_obj_t args[2] = {MP_OBJ_TO_LOCK(lock), wait ? 1 : 0};
    inside_lock_api = true;
    mp_obj_t result = thread_lock_acquire(wait ? 1 : 2, args);
    inside_lock_api = false;
    mp_thread_mutex_unlock(&gil_mutex);
    return result;
}

static void call_release(mp_obj_thread_lock_t *lock) {
    assert(mp_thread_mutex_lock(&gil_mutex, 1) == 1);
    inside_lock_api = true;
    (void)thread_lock_release(MP_OBJ_TO_LOCK(lock));
    inside_lock_api = false;
    mp_thread_mutex_unlock(&gil_mutex);
}

#if MICROPY_PY_THREAD_GIL
static mp_uint_t read_waiters(mp_obj_thread_lock_t *lock) {
    assert(mp_thread_mutex_lock(&gil_mutex, 1) == 1);
    mp_uint_t waiters = lock->waiters;
    mp_thread_mutex_unlock(&gil_mutex);
    return waiters;
}
#endif

static int host_binary_give(SemaphoreHandle_t handle) {
    assert(pthread_mutex_lock(&handle->guard) == 0);
    if (handle->available) {
        assert(pthread_mutex_unlock(&handle->guard) == 0);
        return 0;
    }
    handle->available = true;
    assert(pthread_cond_signal(&handle->changed) == 0);
    assert(pthread_mutex_unlock(&handle->guard) == 0);
    return 1;
}

static int host_semaphore_give(SemaphoreHandle_t handle) {
    atomic_fetch_add(&no_yield_gives, 1);
    return host_binary_give(handle);
}

static void mp_thread_mutex_init(mp_thread_mutex_t *mutex) {
    mutex->handle = calloc(1, sizeof(*mutex->handle));
    assert(mutex->handle != NULL);
    assert(pthread_mutex_init(&mutex->handle->guard, NULL) == 0);
    assert(pthread_cond_init(&mutex->handle->changed, NULL) == 0);
    mutex->handle->available = true;
}

static int mp_thread_mutex_lock(mp_thread_mutex_t *mutex, int wait) {
    SemaphoreHandle_t handle = mutex->handle;
    assert(pthread_mutex_lock(&handle->guard) == 0);
    if (wait) {
        if (mutex != &gil_mutex) {
            atomic_fetch_add(&blocking_user_attempts, 1);
            signal_blocking_attempt();
        }
        while (!handle->available) {
            int result = pthread_cond_wait(&handle->changed, &handle->guard);
            assert(result == 0);
        }
        handle->available = false;
        assert(pthread_mutex_unlock(&handle->guard) == 0);
        return 1;
    }
    if (handle->available) {
        handle->available = false;
        assert(pthread_mutex_unlock(&handle->guard) == 0);
        return 1;
    }
    assert(pthread_mutex_unlock(&handle->guard) == 0);
    return 0;
}

static void mp_thread_mutex_unlock(mp_thread_mutex_t *mutex) {
    assert(host_binary_give(mutex->handle) == 1);
    if (mutex == &gil_mutex) {
        if (inside_lock_api) {
            atomic_fetch_add(&lock_api_gil_exits, 1);
        }
    } else {
        atomic_fetch_add(&yielding_user_unlocks, 1);
    }
    sched_yield();
}

#if MICROPY_PY_THREAD_GIL
static void *blocking_waiter(void *value) {
    mp_obj_thread_lock_t *lock = value;
    assert(call_acquire(lock, true) == mp_const_true);
    assert(thread_lock_locked(MP_OBJ_TO_LOCK(lock)) == mp_const_true);
    call_release(lock);
    signal_worker_done();
    return NULL;
}

static void *cross_thread_releaser(void *value) {
    call_release(value);
    signal_worker_done();
    return NULL;
}

static void test_uncontended_and_nonblocking(void) {
    mp_obj_thread_lock_t *lock = mp_obj_new_thread_lock();
    assert(lock != NULL);
    for (int i = 0; i < 1000; ++i) {
        assert(call_acquire(lock, true) == mp_const_true);
        call_release(lock);
    }
    assert(atomic_load(&no_yield_gives) == 1000);
    assert(atomic_load(&yielding_user_unlocks) == 0);
    assert(atomic_load(&lock_api_gil_exits) == 0);

    assert(call_acquire(lock, true) == mp_const_true);
    assert(call_acquire(lock, false) == mp_const_false);
    assert(thread_lock_locked(MP_OBJ_TO_LOCK(lock)) == mp_const_true);
    call_release(lock);
}

static int test_contended_blocking_and_gil_handoff(void) {
    mp_obj_thread_lock_t *lock = mp_obj_new_thread_lock();
    assert(lock != NULL);
    assert(call_acquire(lock, true) == mp_const_true);
    atomic_store(&no_yield_gives, 0);
    atomic_store(&yielding_user_unlocks, 0);
    atomic_store(&lock_api_gil_exits, 0);
    atomic_store(&blocking_user_attempts, 0);
    pthread_mutex_lock(&event_mutex);
    event_blocking_attempts = 0;
    event_worker_done = 0;
    pthread_mutex_unlock(&event_mutex);

    pthread_t worker;
    assert(pthread_create(&worker, NULL, blocking_waiter, lock) == 0);
    assert(wait_for_event(&event_blocking_attempts, 1));
    assert(read_waiters(lock) == 1);
    call_release(lock);
    assert(wait_for_event(&event_worker_done, 1));
    assert(pthread_join(worker, NULL) == 0);

    if (atomic_load(&yielding_user_unlocks) != 1 ||
        atomic_load(&lock_api_gil_exits) != 2) {
        fprintf(stderr,
                "CONTENDED_HANDOFF_NOT_PRESERVED: user_yields=%d gil_exits=%d\n",
                atomic_load(&yielding_user_unlocks),
                atomic_load(&lock_api_gil_exits));
        return 42;
    }
    assert(atomic_load(&blocking_user_attempts) == 1);
    assert(atomic_load(&no_yield_gives) == 1);
    assert(read_waiters(lock) == 0);
    assert(thread_lock_locked(MP_OBJ_TO_LOCK(lock)) == mp_const_false);
    return 0;
}

static void test_cross_thread_release(void) {
    mp_obj_thread_lock_t *lock = mp_obj_new_thread_lock();
    assert(lock != NULL);
    assert(call_acquire(lock, true) == mp_const_true);
    atomic_store(&no_yield_gives, 0);
    atomic_store(&yielding_user_unlocks, 0);
    pthread_mutex_lock(&event_mutex);
    event_worker_done = 0;
    pthread_mutex_unlock(&event_mutex);

    pthread_t worker;
    assert(pthread_create(&worker, NULL, cross_thread_releaser, lock) == 0);
    assert(wait_for_event(&event_worker_done, 1));
    assert(pthread_join(worker, NULL) == 0);
    assert(atomic_load(&no_yield_gives) == 1);
    assert(atomic_load(&yielding_user_unlocks) == 0);
    assert(call_acquire(lock, false) == mp_const_true);
    call_release(lock);
}
#endif

int main(void) {
    mp_thread_mutex_init(&gil_mutex);
#if MICROPY_PY_THREAD_GIL
    test_uncontended_and_nonblocking();
    if (test_contended_blocking_and_gil_handoff() != 0) {
        return 42;
    }
    test_cross_thread_release();
    puts("PASS uncontended, nonblocking, waiter handoff, and cross-thread release");
#else
    mp_obj_thread_lock_t *lock = mp_obj_new_thread_lock();
    assert(call_acquire(lock, true) == mp_const_true);
    call_release(lock);
    puts("PASS no-GIL fallback semantics");
#endif
    return 0;
}
