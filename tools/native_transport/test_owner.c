#define _POSIX_C_SOURCE 200809L

#include "transport_core.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    coffee_lifecycle_t lifecycle;
    bool started;
    bool fault_requested;
    bool stop_requested;
    bool join_entered;
    bool allow_join;
    bool reserved;
    unsigned cleanup_entries;
    unsigned status_calls;
    unsigned reserve_calls;
    unsigned install_calls[COFFEE_TRANSPORT_PORTS];
    unsigned create_calls[COFFEE_TRANSPORT_PORTS];
    unsigned join_calls[COFFEE_TRANSPORT_PORTS];
    unsigned drain_calls[COFFEE_TRANSPORT_PORTS];
    unsigned delete_calls[COFFEE_TRANSPORT_PORTS];
    unsigned release_calls;
} fake_owner_t;

static int fake_reserve(void *context) {
    fake_owner_t *owner = context;
    owner->reserve_calls++;
    owner->reserved = true;
    return 0;
}

static int fake_install(void *context, unsigned port, const void *config) {
    fake_owner_t *owner = context;
    (void)config;
    owner->install_calls[port]++;
    return 0;
}

static int fake_create(void *context, unsigned direction) {
    fake_owner_t *owner = context;
    owner->create_calls[direction]++;
    return 0;
}

static void fake_request_stop(void *context) {
    (void)context;
}

static int fake_join(void *context, unsigned direction, uint32_t timeout_ms) {
    fake_owner_t *owner = context;
    (void)timeout_ms;
    owner->join_calls[direction]++;
    if (direction == 0) {
        pthread_mutex_lock(&owner->mutex);
        owner->join_entered = true;
        pthread_cond_broadcast(&owner->changed);
        while (!owner->allow_join) {
            pthread_cond_wait(&owner->changed, &owner->mutex);
        }
        pthread_mutex_unlock(&owner->mutex);
    }
    return 0;
}

static int fake_drain(void *context, unsigned port, uint32_t timeout_ms) {
    fake_owner_t *owner = context;
    (void)timeout_ms;
    owner->drain_calls[port]++;
    return 0;
}

static int fake_delete(void *context, unsigned port) {
    fake_owner_t *owner = context;
    owner->delete_calls[port]++;
    return 0;
}

static void fake_release(void *context) {
    fake_owner_t *owner = context;
    owner->release_calls++;
    owner->reserved = false;
}

static const coffee_lifecycle_ops_t fake_ops = {
    .reserve_both = fake_reserve,
    .install_port = fake_install,
    .create_worker = fake_create,
    .request_stop = fake_request_stop,
    .join_worker = fake_join,
    .drain_tx = fake_drain,
    .delete_driver = fake_delete,
    .release_both = fake_release,
};

static void *native_supervisor(void *context) {
    fake_owner_t *owner = context;
    const void *configs[COFFEE_TRANSPORT_PORTS] = {NULL, NULL};
    if (coffee_lifecycle_start(&owner->lifecycle, &fake_ops, owner,
                               configs) != COFFEE_OK) {
        return NULL;
    }

    pthread_mutex_lock(&owner->mutex);
    owner->started = true;
    pthread_cond_broadcast(&owner->changed);
    while (!owner->fault_requested && !owner->stop_requested) {
        pthread_cond_wait(&owner->changed, &owner->mutex);
    }
    bool faulted = owner->fault_requested;
    pthread_mutex_unlock(&owner->mutex);

    if (faulted) {
        coffee_lifecycle_fault(&owner->lifecycle, COFFEE_ERR_TX_IO);
    }
    owner->cleanup_entries++;
    coffee_lifecycle_stop(&owner->lifecycle, &fake_ops, owner, 100, 100);
    return NULL;
}

static void *worker_fault(void *context) {
    fake_owner_t *owner = context;
    pthread_mutex_lock(&owner->mutex);
    owner->fault_requested = true;
    pthread_cond_broadcast(&owner->changed);
    pthread_mutex_unlock(&owner->mutex);
    return NULL;
}

static void *api_stop_request(void *context) {
    fake_owner_t *owner = context;
    pthread_mutex_lock(&owner->mutex);
    owner->stop_requested = true;
    pthread_cond_broadcast(&owner->changed);
    pthread_mutex_unlock(&owner->mutex);
    return NULL;
}

typedef struct {
    pthread_mutex_t mutex;
    bool locked;
    uint8_t output[2 * COFFEE_TRANSPORT_CHUNK_BYTES];
    size_t output_length;
    unsigned finish_calls;
    bool finish_saw_lock;
} serialized_writer_t;

typedef struct {
    serialized_writer_t *writer;
    uint8_t value;
    coffee_forward_result_t result;
    size_t enqueued;
} serialized_thread_t;

static bool serialized_lock(void *context, uint32_t wait_steps) {
    serialized_writer_t *writer = context;
    (void)wait_steps;
    if (pthread_mutex_lock(&writer->mutex) != 0) {
        return false;
    }
    writer->locked = true;
    return true;
}

static void serialized_unlock(void *context) {
    serialized_writer_t *writer = context;
    writer->locked = false;
    pthread_mutex_unlock(&writer->mutex);
}

static int serialized_write(void *context, const uint8_t *bytes,
                            size_t length) {
    serialized_writer_t *writer = context;
    size_t count = length > 3 ? 3 : length;
    memcpy(writer->output + writer->output_length, bytes, count);
    writer->output_length += count;
    const struct timespec delay = {.tv_sec = 0, .tv_nsec = 1000000};
    nanosleep(&delay, NULL);
    return (int)count;
}

static bool serialized_abort(void *context) {
    (void)context;
    return false;
}

static void serialized_pause(void *context) {
    (void)context;
    const struct timespec delay = {.tv_sec = 0, .tv_nsec = 1000000};
    nanosleep(&delay, NULL);
}

static void serialized_finish(void *context,
                              coffee_forward_result_t result,
                              size_t enqueued) {
    serialized_writer_t *writer = context;
    writer->finish_calls++;
    writer->finish_saw_lock = writer->finish_saw_lock && writer->locked &&
        result == COFFEE_FORWARD_COMPLETE &&
        enqueued == COFFEE_TRANSPORT_CHUNK_BYTES;
}

static void *serialized_send(void *context) {
    serialized_thread_t *thread = context;
    uint8_t bytes[COFFEE_TRANSPORT_CHUNK_BYTES];
    memset(bytes, thread->value, sizeof(bytes));
    thread->result = coffee_forward_serialized_chunk(
        COFFEE_DIR_LCC_TO_GICAR, bytes, sizeof(bytes), 20, 20,
        serialized_lock, serialized_unlock, serialized_write,
        serialized_abort, serialized_pause, serialized_finish,
        thread->writer, &thread->enqueued);
    return NULL;
}

static int test_serialized_target_writes_do_not_interleave(void) {
    serialized_writer_t writer = {.finish_saw_lock = true};
    serialized_thread_t first = {.writer = &writer, .value = 0xa5};
    serialized_thread_t second = {.writer = &writer, .value = 0x5a};
    pthread_t first_thread, second_thread;
    CHECK(pthread_mutex_init(&writer.mutex, NULL) == 0);
    CHECK(pthread_create(&first_thread, NULL, serialized_send, &first) == 0);
    CHECK(pthread_create(&second_thread, NULL, serialized_send, &second) == 0);
    CHECK(pthread_join(first_thread, NULL) == 0);
    CHECK(pthread_join(second_thread, NULL) == 0);
    CHECK(first.result == COFFEE_FORWARD_COMPLETE);
    CHECK(second.result == COFFEE_FORWARD_COMPLETE);
    CHECK(first.enqueued == COFFEE_TRANSPORT_CHUNK_BYTES);
    CHECK(second.enqueued == COFFEE_TRANSPORT_CHUNK_BYTES);
    CHECK(writer.output_length == sizeof(writer.output));
    CHECK(writer.finish_calls == 2 && writer.finish_saw_lock);
    size_t transitions = 0;
    for (size_t i = 1; i < writer.output_length; i++) {
        if (writer.output[i] != writer.output[i - 1]) {
            transitions++;
        }
        CHECK(writer.output[i] == 0xa5 || writer.output[i] == 0x5a);
    }
    CHECK(transitions == 1);
    pthread_mutex_destroy(&writer.mutex);
    return 0;
}

int main(void) {
    fake_owner_t owner = {0};
    pthread_t supervisor, fault, stop;
    coffee_lifecycle_init(&owner.lifecycle);
    if (pthread_mutex_init(&owner.mutex, NULL) != 0 ||
        pthread_cond_init(&owner.changed, NULL) != 0) {
        fputs("unable to initialize owner synchronization\n", stderr);
        return 2;
    }

    if (pthread_create(&supervisor, NULL, native_supervisor, &owner) != 0) {
        fputs("unable to start fake native owner\n", stderr);
        return 2;
    }
    pthread_mutex_lock(&owner.mutex);
    while (!owner.started) {
        pthread_cond_wait(&owner.changed, &owner.mutex);
    }
    pthread_mutex_unlock(&owner.mutex);

    if (pthread_create(&fault, NULL, worker_fault, &owner) != 0) {
        fputs("unable to start worker fault witness\n", stderr);
        return 2;
    }
    pthread_join(fault, NULL);

    pthread_mutex_lock(&owner.mutex);
    while (!owner.join_entered) {
        pthread_cond_wait(&owner.changed, &owner.mutex);
    }
    pthread_mutex_unlock(&owner.mutex);

    if (pthread_create(&stop, NULL, api_stop_request, &owner) != 0) {
        fputs("unable to start concurrent stop request\n", stderr);
        return 2;
    }
    pthread_join(stop, NULL);

    pthread_mutex_lock(&owner.mutex);
    if (!owner.stop_requested) {
        pthread_mutex_unlock(&owner.mutex);
        fputs("concurrent stop request was not observed\n", stderr);
        return 1;
    }
    owner.allow_join = true;
    pthread_cond_broadcast(&owner.changed);
    pthread_mutex_unlock(&owner.mutex);

    pthread_join(supervisor, NULL);
    CHECK(owner.status_calls == 0);
    CHECK(owner.cleanup_entries == 1);
    CHECK(owner.reserve_calls == 1 && owner.release_calls == 1);
    CHECK(!owner.reserved);
    CHECK(owner.join_calls[0] == 1 && owner.join_calls[1] == 1);
    CHECK(owner.delete_calls[0] == 1 && owner.delete_calls[1] == 1);
    CHECK(owner.lifecycle.state == COFFEE_STATE_FAULT);
    CHECK(owner.lifecycle.last_error == COFFEE_ERR_TX_IO);
    CHECK(owner.lifecycle.worker_mask == 0);
    CHECK(owner.lifecycle.installed_mask == 0);
    CHECK(!owner.lifecycle.reserved);

    pthread_cond_destroy(&owner.changed);
    pthread_mutex_destroy(&owner.mutex);
    CHECK(test_serialized_target_writes_do_not_interleave() == 0);
    puts("PASS native owner auto-fault cleanup and concurrent stop serialization");
    puts("PASS serialized target writer keeps complete chunks contiguous");
    return 0;
}
