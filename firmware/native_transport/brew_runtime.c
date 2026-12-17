#include "coffee_text.h"
#include "brew_runtime.h"

#include "brew_command_slot.h"
#include "brew_owner.h"
#include "data_plane.h"
#include "machine_event_subscription.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
#include "brew_runtime_host_port.h"
#else
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#endif

#define BREW_TASK_STACK_BYTES 4096U
#define BREW_TASK_PERIOD_MS 200U

enum { BREW_PHASE_STOCK = 0, BREW_PHASE_ERROR = 8 };
_Static_assert(sizeof(TickType_t) == sizeof(uint32_t), "brew clock width");

// Only the RTOS mailbox, cancellation fence and published copies live
// here. Control never lends its live PID, model or shot state to readers.
static const char *TAG = "coffee_brew";
static TaskHandle_t s_task = NULL;
static SemaphoreHandle_t s_management_mutex = NULL;
static coffee_brew_command_t s_command;
static volatile uint32_t s_command_state;
static volatile uint32_t s_epoch;
static portMUX_TYPE s_identity_mux = portMUX_INITIALIZER_UNLOCKED;
/* Rare cancellation metadata shares the existing identity fence. It is kept
 * separate from the runtime task's single-writer status snapshot. */
static coffee_brew_revocation_t s_last_revocation;

static uint8_t s_started;
static uint32_t s_next_command_id;
static uint32_t s_completed_id;
static int32_t s_completed_result;
static uint32_t s_arm_epoch;
static char s_arm_session[COFFEE_BREW_SESSION_BYTES];
static coffee_brew_status_t s_status;
static coffee_machine_event_batch_t *s_machine_event_batch;
static coffee_machine_subscription_baseline_t s_machine_event_baseline;

static const coffee_machine_subscription_filter_t s_brew_machine_event_filter = {
    .direction_mask = 0xffU,
    .signal_mask =
        (1U << COFFEE_BUILTIN_SIGNAL_BREW_BUTTON) |
        (1U << COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON) |
        (1U << COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON),
    .kind_mask = COFFEE_MACHINE_FILTER_SIGNAL |
        COFFEE_MACHINE_FILTER_RISING,
    .view = COFFEE_MACHINE_VIEW_BOTH,
};

#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
static uint32_t s_host_slot_ready_checks;
static uint32_t s_host_slot_take_checks;
#define BREW_SLOT_READY() \
    (++s_host_slot_ready_checks, \
     coffee_brew_command_slot_ready(&s_command_state))
#define BREW_SLOT_TAKE() \
    (++s_host_slot_take_checks, \
     coffee_brew_command_slot_take(&s_command_state))
#else
#define BREW_SLOT_READY() coffee_brew_command_slot_ready(&s_command_state)
#define BREW_SLOT_TAKE() coffee_brew_command_slot_take(&s_command_state)
#endif


void *coffee_brew_take(TickType_t *wake) {
    *wake = xTaskGetTickCount();
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    return coffee_data_plane_take_brew_scratch();
#else
    return coffee_boot_take_brew();
#endif
}

uint64_t coffee_brew_tick(void) {
    return (uint64_t)esp_timer_get_time();
}

bool coffee_brew_wait(TickType_t *wake) {
    vTaskDelayUntil(wake, pdMS_TO_TICKS(BREW_TASK_PERIOD_MS));
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    return false;
#else
    return true;
#endif
}

const coffee_brew_command_t *coffee_brew_take_command(void) {
    return BREW_SLOT_READY() && BREW_SLOT_TAKE() ? &s_command : NULL;
}

void coffee_brew_publish(const coffee_brew_status_t *status, bool complete) {
    // The entire copy is fenced. Reading and writing a non-atomic status
    // concurrently and checking a sequence afterwards would be a data race.
    portENTER_CRITICAL(&s_identity_mux);
    s_status = *status;
    portEXIT_CRITICAL(&s_identity_mux);
    if (complete) {
        s_completed_id = status->command_id;
        s_completed_result = status->command_result;
        coffee_brew_command_slot_complete(&s_command_state);
    }
}

bool coffee_brew_identity_arm(const coffee_brew_command_t *command) {
    portENTER_CRITICAL(&s_identity_mux);
    bool current = command->epoch == coffee_brew_runtime_epoch();
    if (current) {
        memcpy(s_arm_session, command->session_id, sizeof(s_arm_session));
        s_arm_epoch = command->epoch;
    }
    portEXIT_CRITICAL(&s_identity_mux);
    return current;
}

void coffee_brew_identity_disarm(void) {
    portENTER_CRITICAL(&s_identity_mux);
    s_arm_session[0] = 0;
    portEXIT_CRITICAL(&s_identity_mux);
}

#include "brew_runtime_machine_events.inc.h"
#include "brew_runtime_api.inc.h"
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
#include "brew_thermal.h"
#include "brew_runtime_host_test.inc.h"
#endif
