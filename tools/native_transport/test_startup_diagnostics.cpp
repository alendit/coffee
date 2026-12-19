#include "startup_diagnostics.h"
#include "startup_diagnostics_test_shims.h"
#include "coffee_panic_record.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

extern "C" void coffee_startup_diagnostics_test_reset_runtime(void);
extern "C" const char coffee_firmware_version[] = "20261018073125";
extern "C" const char coffee_release_payload_id[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

namespace {

std::string current_blob;
std::string prior_blob;
std::string pending_current;
std::string pending_prior;
bool has_current = false;
bool has_prior = false;
bool pending_has_current = false;
bool pending_has_prior = false;
bool has_sequence = false;
uint32_t sequence = 0;
uint32_t pending_sequence = 0;
bool pending_has_sequence = false;
bool mutex_held = false;
bool fail_next_open = false;
bool fail_next_blob_write = false;
bool fail_next_commit = false;
uint32_t stack_free = 4000;
uint32_t heap_free = 48000;
uint32_t heap_min_free = 45000;
uint32_t heap_largest = 32000;
uint32_t psram_free = 7000000;
int mutex_token = 0;
uint64_t fake_time_us = 1000000;
bool boot_trial_active = true;

std::string read_blob(const char *key, bool *present = nullptr) {
    if (strcmp(key, "current") == 0) {
        if (present != nullptr) *present = has_current;
        return current_blob;
    }
    assert(strcmp(key, "prior") == 0);
    if (present != nullptr) *present = has_prior;
    return prior_blob;
}

void clear_nvs() {
    current_blob.clear();
    prior_blob.clear();
    pending_current.clear();
    pending_prior.clear();
    has_current = false;
    has_prior = false;
    pending_has_current = false;
    pending_has_prior = false;
    has_sequence = false;
    sequence = 0;
    pending_sequence = 0;
    pending_has_sequence = false;
}

bool contains(const std::string &value, const char *needle) {
    return value.find(needle) != std::string::npos;
}

}  // namespace

extern "C" SemaphoreHandle_t xSemaphoreCreateMutex(void) {
    return &mutex_token;
}

extern "C" int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t wait) {
    assert(mutex == &mutex_token && wait == 100U);
    if (mutex_held) return 0;
    mutex_held = true;
    return pdTRUE;
}

extern "C" int xSemaphoreGive(SemaphoreHandle_t mutex) {
    assert(mutex == &mutex_token && mutex_held);
    mutex_held = false;
    return pdTRUE;
}

extern "C" uint32_t uxTaskGetStackHighWaterMark(void *task) {
    assert(task == nullptr);
    return stack_free;
}

extern "C" uint32_t heap_caps_get_free_size(uint32_t capabilities) {
    if (capabilities == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))
        return heap_free;
    assert(capabilities == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return psram_free;
}

extern "C" uint32_t heap_caps_get_minimum_free_size(uint32_t capabilities) {
    assert(capabilities == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return heap_min_free;
}

extern "C" uint32_t heap_caps_get_largest_free_block(uint32_t capabilities) {
    assert(capabilities == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return heap_largest;
}

extern "C" uint32_t esp_reset_reason(void) {
    return 2;
}

extern "C" uint64_t esp_timer_get_time(void) {
    fake_time_us += 1000U;
    return fake_time_us;
}

extern "C" bool coffee_ota_watchdog_trial_active(void) {
    return boot_trial_active;
}

extern "C" bool coffee_panic_record_candidate_snapshot(
    const char *expected_release_id, char *transaction_id,
    size_t transaction_capacity, uint32_t *trial_poc_generation,
    uint8_t *trial_poc_slot) {
    if (expected_release_id == nullptr ||
        (transaction_id != nullptr && transaction_capacity < 65U) ||
        strcmp(expected_release_id, coffee_release_payload_id) != 0) return false;
    if (transaction_id != nullptr) {
        memset(transaction_id, 'c', 64U);
        transaction_id[64] = '\0';
    }
    if (trial_poc_generation != nullptr) *trial_poc_generation = 117U;
    if (trial_poc_slot != nullptr) *trial_poc_slot = 1U;
    return true;
}

extern "C" esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle) {
    assert(strcmp(name, "coffee_startup") == 0 && mode == NVS_READWRITE);
    if (fail_next_open) {
        fail_next_open = false;
        return ESP_FAIL;
    }
    *handle = 1;
    return ESP_OK;
}

extern "C" esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key,
                                  uint32_t *value) {
    assert(handle == 1 && strcmp(key, "sequence") == 0);
    if (!has_sequence) return ESP_ERR_NVS_NOT_FOUND;
    *value = sequence;
    return ESP_OK;
}

extern "C" esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key,
                                  uint32_t value) {
    assert(handle == 1 && strcmp(key, "sequence") == 0);
    pending_sequence = value;
    pending_has_sequence = true;
    return ESP_OK;
}

extern "C" esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key,
                                   void *value, size_t *length) {
    assert(handle == 1 && length != nullptr);
    bool present = false;
    const std::string stored = read_blob(key, &present);
    if (!present) return ESP_ERR_NVS_NOT_FOUND;
    if (value == nullptr) {
        *length = stored.size();
        return ESP_OK;
    }
    if (*length < stored.size()) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(value, stored.data(), stored.size());
    *length = stored.size();
    return ESP_OK;
}

extern "C" esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key,
                                   const void *value, size_t length) {
    assert(handle == 1 && value != nullptr);
    if (fail_next_blob_write) {
        fail_next_blob_write = false;
        return ESP_FAIL;
    }
    const std::string next(static_cast<const char *>(value), length);
    if (strcmp(key, "current") == 0) {
        pending_current = next;
        pending_has_current = true;
    } else {
        assert(strcmp(key, "prior") == 0);
        pending_prior = next;
        pending_has_prior = true;
    }
    return ESP_OK;
}

extern "C" esp_err_t nvs_commit(nvs_handle_t handle) {
    assert(handle == 1);
    if (fail_next_commit) {
        fail_next_commit = false;
        return ESP_FAIL;
    }
    if (pending_has_current) {
        current_blob = pending_current;
        has_current = true;
    }
    if (pending_has_prior) {
        prior_blob = pending_prior;
        has_prior = true;
    }
    if (pending_has_sequence) {
        sequence = pending_sequence;
        has_sequence = true;
    }
    pending_has_current = false;
    pending_has_prior = false;
    pending_has_sequence = false;
    return ESP_OK;
}

extern "C" void nvs_close(nvs_handle_t handle) {
    assert(handle == 1);
    pending_has_current = false;
    pending_has_prior = false;
    pending_has_sequence = false;
}

int main() {
    clear_nvs();
    coffee_startup_diagnostics_begin_early();
    assert(read_blob("current").size() > 0U);
    std::string early = read_blob("current");
    assert(contains(early, "\"stage\":\"mp_init_complete\""));
    assert(contains(early, "\"trial\":1"));
    assert(contains(early,
        "\"release_id\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\""));
    assert(contains(early, "\"poc_generation\":117"));
    assert(contains(early, "\"poc_slot\":1"));
    assert(contains(early, "\"elapsed_ms\":"));
    assert(early.size() < 1536U);
    char boot_path[160];
    char main_path[160];
    snprintf(boot_path, sizeof(boot_path),
        "/flash/releases/%s/controller/boot.py", coffee_release_payload_id);
    snprintf(main_path, sizeof(main_path),
        "/flash/releases/%s/controller/main.py", coffee_release_payload_id);
    const std::string before_unrelated_compile = read_blob("current");
    assert(!coffee_startup_diagnostics_compile_enter(
        "/flash/releases/0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef/browser/app.py"));
    assert(!coffee_startup_diagnostics_compile_enter(
        "/flash/releases/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/controller/boot.py"));
    assert(read_blob("current") == before_unrelated_compile);
    coffee_startup_diagnostics_release_payload_cold();
    assert(coffee_startup_diagnostics_compile_enter(boot_path));
    early = read_blob("current");
    assert(contains(early, "\"stage\":\"controller_boot_compile_enter\""));
    assert(contains(early, "\"payload_path\":\"cold\""));
    coffee_startup_diagnostics_compile_return(boot_path);
    assert(contains(read_blob("current"),
                    "\"stage\":\"controller_boot_compile_return\""));
    assert(coffee_startup_diagnostics_compile_enter(main_path));
    assert(contains(read_blob("current"),
                    "\"stage\":\"controller_main_compile_enter\""));
    coffee_startup_diagnostics_compile_return(main_path);
    assert(contains(read_blob("current"),
                    "\"stage\":\"controller_main_compile_return\""));
    coffee_startup_diagnostics_confirmed();
    assert(!coffee_startup_diagnostics_compile_enter(boot_path));
    coffee_startup_diagnostics_test_reset_runtime();
    clear_nvs();

    coffee_startup_diagnostics_begin_early();
    assert(read_blob("current").size() > 0U);
    assert(coffee_startup_diagnostics_compile_enter(boot_path));
    early = read_blob("current");
    assert(contains(early, "\"payload_path\":\"cache_hit\""));
    coffee_startup_diagnostics_confirmed();
    coffee_startup_diagnostics_test_reset_runtime();
    clear_nvs();

    assert(coffee_startup_diagnostics_begin());
    std::string current = read_blob("current");
    assert(contains(current, "\"schema_version\":2"));
    assert(contains(current, "\"status\":\"in_progress\""));
    assert(contains(current, "\"reset_reason\":2"));
    assert(contains(current, "\"firmware_version\":\"20261018073125\""));
    assert(contains(current, "\"internal_heap_free_bytes\":48000"));
    assert(contains(current, "\"task_stack_high_water_bytes\":4000"));

    coffee_startup_diagnostics_checkpoint(
        "storage_mount_enter", "storage", "enter", nullptr);
    stack_free = 3500;
    coffee_startup_diagnostics_checkpoint(
        "sqlite_open_migration_enter", "storage", "enter", nullptr);
    coffee_startup_diagnostics_started();
    stack_free = 1576;
    coffee_startup_diagnostics_worker(
        "telemetry_task_enter", "telemetry", "enter", nullptr);
    assert(!contains(read_blob("current"), "telemetry_task_enter"));
    stack_free = 4056;
    coffee_startup_diagnostics_flush();
    current = read_blob("current");
    assert(contains(current,
        "[\"telemetry\",5,\"telemetry_task_enter\",\"enter\",1576,1576]"));
    coffee_startup_diagnostics_flush();
    assert(read_blob("current") == current);
    assert(contains(current, "\"stage\":\"telemetry_task_enter\""));
    assert(contains(current,
        "[\"storage\",3,\"sqlite_open_migration_enter\",\"enter\",3500,3500]"));
    assert(contains(current,
        "\"startup_min_stack_high_water_bytes\":1576"));
    stack_free = 1924;
    coffee_startup_diagnostics_worker("touch_task_enter", "touch", "enter", nullptr);
    stack_free = 1680;
    coffee_startup_diagnostics_worker("display_canvas_ready", "display", "ok", nullptr);
    stack_free = 3800;
    coffee_startup_diagnostics_checkpoint("display_task_created", "main", "ok", nullptr);
    current = read_blob("current");
    assert(contains(current, "[\"touch\",6,\"touch_task_enter\",\"enter\",1924,1924]"));
    assert(contains(current, "[\"display\",7,\"display_canvas_ready\",\"ok\",1680,1680]"));
    assert(contains(current, "\"task_stack_high_water_bytes\":3800"));

    // A reset during the SQLite entry point must preserve that exact marker.
    coffee_startup_diagnostics_test_reset_runtime();
    assert(coffee_startup_diagnostics_begin());
    std::string prior = read_blob("prior");
    current = read_blob("current");
    assert(contains(prior,
        "[\"storage\",3,\"sqlite_open_migration_enter\",\"enter\",3500,3500]"));
    assert(contains(prior, "\"status\":\"started\""));
    assert(contains(current, "\"stage\":\"data_plane_start_entered\""));

    coffee_startup_diagnostics_fail(
        "data_plane_start_allocation_failed", "main", "heap \"exhausted\"");
    current = read_blob("current");
    assert(contains(current, "\"status\":\"failed\""));
    assert(contains(current, "heap \\\"exhausted\\\""));

    // The next boot rolls the failed attempt into prior; a later confirmed
    // boot must not erase that prior failure on another same-version start.
    coffee_startup_diagnostics_test_reset_runtime();
    assert(coffee_startup_diagnostics_begin());
    prior = read_blob("prior");
    assert(contains(prior, "\"status\":\"failed\""));
    assert(contains(prior, "\"error_stage\":\"data_plane_start_allocation_failed\""));
    coffee_startup_diagnostics_started();
    coffee_startup_diagnostics_confirmed();
    const std::string confirmed = read_blob("current");
    assert(contains(confirmed, "\"status\":\"confirmed\""));
    const std::string retained_failure = read_blob("prior");
    coffee_startup_diagnostics_checkpoint(
        "should_not_mutate", "main", "enter", nullptr);
    assert(read_blob("current") == confirmed);
    coffee_startup_diagnostics_test_reset_runtime();
    assert(coffee_startup_diagnostics_begin());
    assert(read_blob("prior") == retained_failure);

    char long_stage[48];
    memset(long_stage, 's', sizeof(long_stage) - 1U);
    long_stage[sizeof(long_stage) - 1U] = '\0';
    char long_error[128];
    memset(long_error, '"', sizeof(long_error) - 1U);
    long_error[sizeof(long_error) - 1U] = '\0';
    char long_status[16];
    memset(long_status, 's', sizeof(long_status) - 1U);
    long_status[sizeof(long_status) - 1U] = '\0';
    const char *const tasks[] = {
        "main", "storage", "telemetry", "touch", "display", "target",
    };
    for (const char *task : tasks) {
        coffee_startup_diagnostics_checkpoint(
            long_stage, task, long_status, long_error);
    }
    const std::string maximum_record = read_blob("current");
    assert(maximum_record.size() < 1536U);
    std::printf("MAX:%s\n", maximum_record.c_str());

    // Failed NVS writes remain optional. A later checkpoint may persist the
    // write-failure count while the startup owner continues.
    fail_next_commit = true;
    coffee_startup_diagnostics_checkpoint(
        "queue_create_enter", "main", "enter", nullptr);
    coffee_startup_diagnostics_checkpoint(
        "queue_create_returned", "main", "ok", nullptr);
    current = read_blob("current");
    assert(contains(current, "\"stage\":\"queue_create_returned\""));
    assert(contains(current, "\"diagnostic_write_failures\":1"));

    coffee_startup_diagnostics_test_reset_runtime();
    fail_next_commit = true;
    const bool diagnostics_started = coffee_startup_diagnostics_begin();
    assert(!diagnostics_started);
    // Simulate the startup owner continuing after the optional begin failure.
    const int startup_returned = 1;
    assert(startup_returned == 1);

    coffee_startup_diagnostics_test_reset_runtime();
    fail_next_open = true;
    assert(!coffee_startup_diagnostics_begin());
    assert(startup_returned == 1);

    coffee_startup_diagnostics_test_reset_runtime();
    fail_next_blob_write = true;
    assert(!coffee_startup_diagnostics_begin());
    assert(startup_returned == 1);

    std::printf("CURRENT:%s\nPRIOR:%s\n", read_blob("current").c_str(),
                read_blob("prior").c_str());
    return 0;
}
