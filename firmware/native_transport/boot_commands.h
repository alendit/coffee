#pragma once
#include <stdint.h>

// Platform operations run synchronously. A successful task creation
// transfers its context before the next request can be issued.
#define COFFEE_BOOT_IDLE 0U
#define COFFEE_BOOT_READY 1U
#define COFFEE_BOOT_FAILED 2U
#define COFFEE_BOOT_INIT 3U
#define COFFEE_BOOT_CAPTURE_LOCK 4U
#define COFFEE_BOOT_UI 5U
#define COFFEE_BOOT_UI_LOCK 6U
#define COFFEE_BOOT_WAKE 7U
#define COFFEE_BOOT_RING 8U
#define COFFEE_BOOT_LOAD_TARGET 9U
#define COFFEE_BOOT_RESET_DISPLAY 10U
#define COFFEE_BOOT_CAPTURE_ITEMS 11U
#define COFFEE_BOOT_CAPTURES 12U
#define COFFEE_BOOT_EVENT_ITEMS 13U
#define COFFEE_BOOT_EVENTS 14U
#define COFFEE_BOOT_JOB_ITEMS 15U
#define COFFEE_BOOT_JOBS 16U
#define COFFEE_BOOT_LOGS 17U
#define COFFEE_BOOT_OTA 18U
#define COFFEE_BOOT_SHOTS 19U
#define COFFEE_BOOT_JSON 20U
#define COFFEE_BOOT_BREW 21U
#define COFFEE_BOOT_TELEMETRY 22U
#define COFFEE_BOOT_BIND 23U
#define COFFEE_BOOT_STORAGE 24U
#define COFFEE_BOOT_UNBIND 25U
#define COFFEE_BOOT_PUBLISH 26U
#define COFFEE_BOOT_GATE 27U
#define COFFEE_BOOT_READER 28U
#define COFFEE_BOOT_WAIT_FIRST 29U
#define COFFEE_BOOT_WAIT_READY 30U
#define COFFEE_BOOT_TOUCH 31U
#define COFFEE_BOOT_DISPLAY 32U
#define COFFEE_BOOT_PUMP 33U
#define COFFEE_BOOT_STARTED 34U
#define COFFEE_BOOT_DELETE_QUEUE 35U
#define COFFEE_BOOT_FREE 36U
#define COFFEE_BOOT_DROP_TELEMETRY 37U
#define COFFEE_BOOT_DROP_BREW 38U
#define COFFEE_BOOT_DROP_SHOTS 39U

struct CoffeeBoot {
    CoffeeBoot() = default;
    CoffeeBoot(const CoffeeBoot &) = delete;
    CoffeeBoot &operator=(const CoffeeBoot &) = delete;
private:
    [[maybe_unused]] uintptr_t owner[16] = {};
};

struct CoffeeBootCommand {
    void *resource;
    void *events;
    void *jobs;
    void *logs;
    void *ota;
    bool cold;
};
extern "C" uint8_t coffee_boot_next(CoffeeBoot *, CoffeeBootCommand *, bool);
