#define _POSIX_C_SOURCE 200809L
#include "brew_command_slot.h"
#include "brew_runtime.h"

#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct {
    volatile uint32_t state;
    uint32_t payload;
    uint32_t seen[2];
} slot_test_t;

static void *task_owner(void *argument) {
    slot_test_t *test = argument;
    for (unsigned i = 0; i < 2; ++i) {
        while (!coffee_brew_command_slot_take(&test->state)) sched_yield();
        test->seen[i] = test->payload;
        struct timespec pause = { 0, 20000000 };
        nanosleep(&pause, NULL);
        coffee_brew_command_slot_complete(&test->state);
    }
    return NULL;
}

static void require(bool condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

int main(void) {
    require(!coffee_brew_update_command_allowed(true,
                COFFEE_BREW_CMD_ARM, COFFEE_BREW_CMD_UPDATE_END),
            "update reservation rejects arm");
    require(!coffee_brew_update_command_allowed(true,
                COFFEE_BREW_CMD_REPLACE, COFFEE_BREW_CMD_UPDATE_END),
            "update reservation rejects replacement");
    require(coffee_brew_update_command_allowed(true,
                COFFEE_BREW_CMD_UPDATE_END, COFFEE_BREW_CMD_UPDATE_END),
            "update reservation permits release");
    slot_test_t test = {0};
    require(coffee_brew_command_slot_begin(&test.state), "first producer owns idle slot");
    test.payload = 101;
    coffee_brew_command_slot_publish(&test.state);
    require(coffee_brew_command_slot_state(&test.state) == 2,
            "request is published for the task");
    require(!coffee_brew_command_slot_begin(&test.state),
            "timed-out caller cannot reclaim ready request");
    require(test.payload == 101, "pending request payload remains owned");

    pthread_t task;
    require(pthread_create(&task, NULL, task_owner, &test) == 0,
            "start task owner");
    while (coffee_brew_command_slot_state(&test.state) != 4) sched_yield();
    require(test.seen[0] == 101, "task executes original pending request");
    require(coffee_brew_command_slot_begin(&test.state),
            "completed slot can be reused");
    test.payload = 202;
    coffee_brew_command_slot_publish(&test.state);
    require(pthread_join(task, NULL) == 0, "join task owner");
    require(test.seen[1] == 202, "task executes next request after completion");
    require(coffee_brew_command_slot_state(&test.state) == 4,
            "task publishes terminal completion");
    puts("PASS timeout retains task ownership; busy retry; completed-slot reuse");
    return 0;
}
