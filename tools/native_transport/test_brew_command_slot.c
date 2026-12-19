// Exercise the real mailbox with delayed platform scheduling.
#define main cycle_witness_main
#include "test_brew_runtime_cycle.c"
#undef main

static void test_worker_start_and_delayed_arm(void) {
    coffee_brew_status_t status = {0};
    bool create_failed;
    for (fail_launch = 1; fail_launch <= 3; ++fail_launch) {
        create_failed = fail_launch != 3;
        assert(!coffee_brew_runtime_start(&create_failed));
        assert(create_failed == (fail_launch == 3));
        coffee_brew_runtime_status(&status);
        assert(status.phase == 8 && status.reason[0]);
        assert(!batches && !mutexes && !launches);
        assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_UNAVAILABLE);
    }
    fail_launch = 0;
    reenter_launch = true;
    assert(coffee_brew_runtime_start(&create_failed) && coffee_brew_runtime_start(&create_failed));
    assert(!create_failed && !reenter_launch);
    assert(batches == 1 && mutexes == 1 && launches == 1);

    setup_runtime(false);
    assert(command(COFFEE_BREW_CMD_CONFIGURE, &status) == COFFEE_BREW_RESULT_OK);
    pause_worker = true;
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_TIMEOUT);
    assert(status.management_busy);
    assert(command(COFFEE_BREW_CMD_RESET, &status) == COFFEE_BREW_RESULT_BUSY);
    uint32_t epoch = coffee_brew_runtime_epoch();
    coffee_brew_runtime_revoke(TEST_SESSION, "workspace_reset", "test");
    coffee_brew_runtime_revoke(TEST_SESSION, "cleanup", "test");
    assert(coffee_brew_runtime_epoch() == epoch + 1);
    pause_worker = false;
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(!status.management_busy && !status.armed && status.configured);
    assert(command(COFFEE_BREW_CMD_ARM, &status) == COFFEE_BREW_RESULT_OK);
    assert(status.armed);

    // Check readiness once even with no waiting budget. The driver
    // must not run a control turn to satisfy this producer.
    coffee_brew_command_t reset = {.kind = COFFEE_BREW_CMD_RESET};
    const uint32_t previous = status.command_id;
    assert(coffee_brew_runtime_command(&reset, 0, &status) == COFFEE_BREW_RESULT_TIMEOUT);
    assert(status.command_id == previous && status.management_busy && status.armed);
    assert(coffee_brew_runtime_command(&reset, 0, NULL) == COFFEE_BREW_RESULT_BUSY);
    coffee_brew_runtime_host_test_task_once();
    coffee_brew_runtime_status(&status);
    assert(status.command_id != previous && !status.management_busy && !status.armed);
}

int main(void) {
    test_worker_start_and_delayed_arm();
    return 0;
}
