#include "startup_diagnostics.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "coffee_ota_bootwatch.h"
#include "coffee_panic_record.h"
#ifdef COFFEE_STARTUP_DIAGNOSTICS_TESTING
#include "startup_diagnostics_test_shims.h"
#else
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#endif

extern "C" const char coffee_firmware_version[];
extern "C" const char coffee_release_payload_id[];

namespace {

constexpr char kNamespace[] = "coffee_startup";
constexpr char kCurrentKey[] = "current";
constexpr char kPriorKey[] = "prior";
constexpr char kSequenceKey[] = "sequence";
constexpr uint32_t kSchemaVersion = 2;
constexpr size_t kRecordBytes = 1536;
constexpr TickType_t kLockWait = pdMS_TO_TICKS(100);
constexpr size_t kParticipantCount = 6;
const char *const kParticipantNames[kParticipantCount] = {
    "main", "storage", "telemetry", "touch", "display", "target",
};

struct Participant {
    uint32_t sequence;
    uint32_t stack_high_water_bytes;
    uint32_t min_stack_high_water_bytes;
    char stage[48];
    char status[16];
};

struct Record {
    uint32_t sequence;
    uint32_t reset_reason;
    uint32_t startup_elapsed_ms;
    uint32_t trial_active;
    uint32_t poc_trial_generation;
    uint32_t poc_candidate_slot;
    uint32_t internal_heap_free_bytes;
    uint32_t internal_heap_min_free_bytes;
    uint32_t internal_heap_largest_block_bytes;
    uint32_t psram_heap_free_bytes;
    uint32_t task_stack_high_water_bytes;
    uint32_t startup_min_stack_high_water_bytes;
    char firmware_version[32];
    char release_id[65];
    char release_payload_path[16];
    char stage[48];
    char task[24];
    char status[16];
    char stage_status[16];
    char error[128];
    char error_stage[48];
    char error_task[24];
    char diagnostic_error[48];
    uint32_t diagnostic_write_failures;
    Participant participants[kParticipantCount];
};

SemaphoreHandle_t s_mutex = nullptr;
bool s_active = false;
uint64_t s_started_us = 0;
Record s_record = {};
// Shared serialized bytes and fixed participant slots keep checkpoint callers
// allocation-free and avoid large temporary buffers on the storage stack.
char s_json[kRecordBytes] = {};

// One boot creates one telemetry task (two stages), one touch task (two)
// and one display task (at most three, including early exit). Writers
// reserve a distinct slot and publish the stage last. There is no reuse
// across task lifetimes or dependency on the writer's stack.
struct WorkerStage {
    const char *stage, *task, *status, *error;
    uint32_t stack_free;
};
constexpr uint32_t kWorkerStages = 2 + 2 + 3;
WorkerStage s_workers[kWorkerStages] = {};
uint32_t s_reserved = 0, s_flushed = 0;


void copy_text(char *target, size_t capacity, const char *value) {
    if (target == nullptr || capacity == 0) return;
    if (value == nullptr) value = "";
    size_t index = 0;
    while (index + 1 < capacity && value[index] != '\0') {
        target[index] = value[index];
        ++index;
    }
    target[index] = '\0';
}

void format_error_code(char *target, size_t capacity, const char *prefix,
                       int32_t code) {
    if (target == nullptr || capacity == 0) return;
    copy_text(target, capacity, prefix);
    size_t used = strlen(target);
    if (used + 1 < capacity) target[used++] = ':';
    uint32_t magnitude;
    if (code < 0) {
        if (used + 1 < capacity) target[used++] = '-';
        magnitude = static_cast<uint32_t>(-static_cast<int64_t>(code));
    } else {
        magnitude = static_cast<uint32_t>(code);
    }
    char digits[10];
    size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (magnitude % 10U));
        magnitude /= 10U;
    } while (magnitude != 0 && count < sizeof(digits));
    while (count > 0 && used + 1 < capacity) {
        target[used++] = digits[--count];
    }
    target[used] = '\0';
}

Participant *participant_for(const char *task) {
    for (size_t index = 0; index < kParticipantCount; ++index) {
        if (task != nullptr && strcmp(task, kParticipantNames[index]) == 0) {
            return &s_record.participants[index];
        }
    }
    return nullptr;
}

void sample_resources(const char *task, uint32_t worker_free = UINT32_MAX) {
    const uint32_t internal_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t psram_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    s_record.internal_heap_free_bytes = heap_caps_get_free_size(internal_caps);
    s_record.internal_heap_min_free_bytes =
        heap_caps_get_minimum_free_size(internal_caps);
    s_record.internal_heap_largest_block_bytes =
        heap_caps_get_largest_free_block(internal_caps);
    s_record.psram_heap_free_bytes = heap_caps_get_free_size(psram_caps);
    // FreeRTOS reports each task's low-water mark, not its live stack pointer.
    const uint32_t stack_free = worker_free != UINT32_MAX ? worker_free :
        static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    s_record.task_stack_high_water_bytes = stack_free;
    if (s_record.startup_min_stack_high_water_bytes == UINT32_MAX ||
        stack_free < s_record.startup_min_stack_high_water_bytes) {
        s_record.startup_min_stack_high_water_bytes = stack_free;
    }
    copy_text(s_record.task, sizeof(s_record.task), task);
    Participant *participant = participant_for(task);
    if (participant != nullptr) {
        participant->stack_high_water_bytes = stack_free;
        if (participant->sequence == 0 ||
            participant->min_stack_high_water_bytes == UINT32_MAX ||
            stack_free < participant->min_stack_high_water_bytes) {
            participant->min_stack_high_water_bytes = stack_free;
        }
    }
}

bool append_text(size_t *used, const char *text) {
    if (used == nullptr || text == nullptr) return false;
    while (*text != '\0') {
        if (*used + 1 >= sizeof(s_json)) return false;
        s_json[(*used)++] = *text++;
    }
    s_json[*used] = '\0';
    return true;
}

bool append_uint(size_t *used, uint32_t value) {
    char digits[10];
    size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10U));
        value /= 10U;
    } while (value != 0 && count < sizeof(digits));
    while (count > 0) {
        if (*used + 1 >= sizeof(s_json)) return false;
        s_json[(*used)++] = digits[--count];
    }
    s_json[*used] = '\0';
    return true;
}

bool append_string(size_t *used, const char *value) {
    if (!append_text(used, "\"")) return false;
    if (value == nullptr) value = "";
    for (size_t index = 0; value[index] != '\0'; ++index) {
        const unsigned char ch = static_cast<unsigned char>(value[index]);
        if (ch == '"' || ch == '\\') {
            if (!append_text(used, "\\")) return false;
            if (*used + 1 >= sizeof(s_json)) return false;
            s_json[(*used)++] = static_cast<char>(ch);
            s_json[*used] = '\0';
        } else {
            if (*used + 1 >= sizeof(s_json)) return false;
            s_json[(*used)++] = ch >= 0x20U ? static_cast<char>(ch) : ' ';
            s_json[*used] = '\0';
        }
    }
    return append_text(used, "\"");
}

bool append_number_field(size_t *used, const char *name, uint32_t value) {
    return append_string(used, name) && append_text(used, ":") &&
           append_uint(used, value);
}

bool append_string_field(size_t *used, const char *name, const char *value) {
    return append_string(used, name) && append_text(used, ":") &&
           append_string(used, value);
}

bool serialize_record() {
    size_t used = 0;
    s_json[0] = '\0';
    if (!append_text(&used, "{\"schema_version\":" ) ||
        !append_uint(&used, kSchemaVersion) || !append_text(&used, ",")) {
        return false;
    }
    if (!append_number_field(&used, "sequence", s_record.sequence) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "firmware_version",
                             s_record.firmware_version) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "release_id", s_record.release_id) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "reset_reason", s_record.reset_reason) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "elapsed_ms",
                             s_record.startup_elapsed_ms) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "trial", s_record.trial_active) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "poc_generation",
                             s_record.poc_trial_generation) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "poc_slot",
                             s_record.poc_candidate_slot) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "payload_path",
                             s_record.release_payload_path) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "stage", s_record.stage) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "task", s_record.task) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "status", s_record.status) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "stage_status", s_record.stage_status) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "error", s_record.error) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "error_stage", s_record.error_stage) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "error_task", s_record.error_task) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "internal_heap_free_bytes",
                             s_record.internal_heap_free_bytes) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "internal_heap_min_free_bytes",
                             s_record.internal_heap_min_free_bytes) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "internal_heap_largest_block_bytes",
                             s_record.internal_heap_largest_block_bytes) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "psram_heap_free_bytes",
                             s_record.psram_heap_free_bytes) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "task_stack_high_water_bytes",
                             s_record.task_stack_high_water_bytes) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "startup_min_stack_high_water_bytes",
                             s_record.startup_min_stack_high_water_bytes) ||
        !append_text(&used, ",") ||
        !append_number_field(&used, "diagnostic_write_failures",
                             s_record.diagnostic_write_failures) ||
        !append_text(&used, ",") ||
        !append_string_field(&used, "diagnostic_error",
                             s_record.diagnostic_error) ||
        !append_text(&used, ",\"participants\":[")) return false;

    for (size_t index = 0; index < kParticipantCount; ++index) {
        const Participant &participant = s_record.participants[index];
        if (index != 0 && !append_text(&used, ",")) return false;
        if (!append_text(&used, "[")) return false;
        if (!append_string(&used, kParticipantNames[index]) ||
            !append_text(&used, ",") ||
            !append_uint(&used, participant.sequence) ||
            !append_text(&used, ",") ||
            !append_string(&used, participant.stage) ||
            !append_text(&used, ",") ||
            !append_string(&used, participant.status) ||
            !append_text(&used, ",") ||
            !append_uint(&used, participant.stack_high_water_bytes) ||
            !append_text(&used, ",") ||
            !append_uint(&used, participant.min_stack_high_water_bytes) ||
            !append_text(&used, "]")) return false;
    }
    return append_text(&used, "]}");
}

bool is_confirmed_record(const char *value) {
    return value != nullptr &&
        strstr(value, "\"status\":\"confirmed\"") != nullptr;
}

bool commit_record(nvs_handle_t handle) {
    if (!serialize_record()) return false;
    esp_err_t result = nvs_set_blob(handle, kCurrentKey, s_json,
                                    strlen(s_json));
    if (result == ESP_OK) {
        result = nvs_set_u32(handle, kSequenceKey, s_record.sequence);
    }
    if (result == ESP_OK) result = nvs_commit(handle);
    if (result != ESP_OK) {
        ++s_record.diagnostic_write_failures;
        format_error_code(s_record.diagnostic_error,
                          sizeof(s_record.diagnostic_error), "nvs",
                          static_cast<int32_t>(result));
        return false;
    }
    s_record.diagnostic_error[0] = '\0';
    return true;
}

void remember_error(const char *stage, const char *task, const char *error) {
    if (error == nullptr || error[0] == '\0') return;
    copy_text(s_record.error, sizeof(s_record.error), error);
    copy_text(s_record.error_stage, sizeof(s_record.error_stage), stage);
    copy_text(s_record.error_task, sizeof(s_record.error_task), task);
}

bool lock_writer() {
    return s_mutex != nullptr && xSemaphoreTake(s_mutex, kLockWait) == pdTRUE;
}

void unlock_writer() {
    if (s_mutex != nullptr) xSemaphoreGive(s_mutex);
}

void record_locked(const char *stage, const char *task, const char *stage_status,
                   const char *error, const char *overall_status, uint32_t worker_free) {
    const uint64_t now_us = static_cast<uint64_t>(esp_timer_get_time());
    if (s_started_us != 0U && now_us >= s_started_us) {
        const uint64_t elapsed_ms = (now_us - s_started_us) / 1000U;
        s_record.startup_elapsed_ms = elapsed_ms > UINT32_MAX ? UINT32_MAX :
            static_cast<uint32_t>(elapsed_ms);
    }
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        s_record.sequence = s_record.sequence == UINT32_MAX ? 1U :
                            s_record.sequence + 1U;
        copy_text(s_record.stage, sizeof(s_record.stage), stage);
        copy_text(s_record.stage_status, sizeof(s_record.stage_status),
                  stage_status);
        Participant *participant = participant_for(task);
        if (participant != nullptr) {
            participant->sequence = s_record.sequence;
            copy_text(participant->stage, sizeof(participant->stage), stage);
            copy_text(participant->status, sizeof(participant->status),
                      stage_status);
        }
        if (overall_status != nullptr) {
            copy_text(s_record.status, sizeof(s_record.status), overall_status);
        }
        remember_error(stage, task, error);
        sample_resources(task, worker_free);
        commit_record(handle);
        sample_resources(task, worker_free);
        nvs_close(handle);
    } else {
        ++s_record.diagnostic_write_failures;
        format_error_code(s_record.diagnostic_error,
                          sizeof(s_record.diagnostic_error), "nvs_open",
                          static_cast<int32_t>(result));
    }
}

void flush_locked() {
    while (s_flushed < kWorkerStages) {
        const auto &slot = s_workers[s_flushed];
        const char *stage = __atomic_load_n(&slot.stage, __ATOMIC_ACQUIRE);
        if (!stage) break;
        record_locked(stage, slot.task, slot.status, slot.error, nullptr, slot.stack_free);
        ++s_flushed;
    }
}

void update_record(const char *stage, const char *task, const char *stage_status,
                   const char *error, const char *overall_status,
                   bool finish_attempt = false) {
    if (!lock_writer()) return;
    if (s_active) {
        if (finish_attempt || (task && strcmp(task, "main") == 0)) flush_locked();
        record_locked(stage, task, stage_status, error, overall_status, UINT32_MAX);
        if (finish_attempt) s_active = false;
    }
    unlock_writer();
}

}  // namespace

static bool begin_record(const char *initial_stage) {
    const uint64_t started_us = static_cast<uint64_t>(esp_timer_get_time());
    if (s_mutex == nullptr) s_mutex = xSemaphoreCreateMutex();
    if (!lock_writer()) return false;
    if (s_active) {
        unlock_writer();
        return true;
    }

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) {
        unlock_writer();
        return false;
    }

    uint32_t previous_sequence = 0;
    result = nvs_get_u32(handle, kSequenceKey, &previous_sequence);
    if (result != ESP_OK && result != ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        unlock_writer();
        return false;
    }

    size_t previous_length = 0;
    result = nvs_get_blob(handle, kCurrentKey, nullptr, &previous_length);
    if (result == ESP_OK) {
        if (previous_length >= sizeof(s_json)) {
            nvs_close(handle);
            unlock_writer();
            return false;
        }
        size_t read_length = previous_length;
        result = nvs_get_blob(handle, kCurrentKey, s_json, &read_length);
        if (result != ESP_OK || read_length != previous_length) {
            nvs_close(handle);
            unlock_writer();
            return false;
        }
        s_json[read_length] = '\0';
        if (!is_confirmed_record(s_json)) {
            result = nvs_set_blob(handle, kPriorKey, s_json, read_length);
            if (result != ESP_OK) {
                nvs_close(handle);
                unlock_writer();
                return false;
            }
        }
    } else if (result != ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        unlock_writer();
        return false;
    }

    memset(&s_record, 0, sizeof(s_record));
    s_record.sequence = previous_sequence == UINT32_MAX ? 1U :
                        previous_sequence + 1U;
    s_record.reset_reason = static_cast<uint32_t>(esp_reset_reason());
    s_started_us = started_us;
    copy_text(s_record.firmware_version, sizeof(s_record.firmware_version),
              coffee_firmware_version);
    copy_text(s_record.release_id, sizeof(s_record.release_id),
              coffee_release_payload_id);
    copy_text(s_record.release_payload_path,
              sizeof(s_record.release_payload_path), "unobserved");
    s_record.poc_candidate_slot = UINT32_MAX;
    uint8_t candidate_slot = UINT8_MAX;
    if (coffee_ota_watchdog_trial_active() &&
        coffee_panic_record_candidate_snapshot(
            s_record.release_id, nullptr, 0U,
            &s_record.poc_trial_generation,
            &candidate_slot)) {
        s_record.trial_active = 1U;
        s_record.poc_candidate_slot = candidate_slot;
    } else {
        s_record.poc_trial_generation = 0U;
        s_record.poc_candidate_slot = UINT32_MAX;
    }
    s_record.startup_min_stack_high_water_bytes = UINT32_MAX;
    copy_text(s_record.status, sizeof(s_record.status), "in_progress");
    for (size_t index = 0; index < kParticipantCount; ++index) {
        copy_text(s_record.participants[index].stage,
                  sizeof(s_record.participants[index].stage), "not_started");
        copy_text(s_record.participants[index].status,
                  sizeof(s_record.participants[index].status), "not_started");
        s_record.participants[index].min_stack_high_water_bytes = UINT32_MAX;
    }
    s_active = true;
    const uint64_t now_us = static_cast<uint64_t>(esp_timer_get_time());
    const uint64_t elapsed_ms = now_us >= s_started_us ?
        (now_us - s_started_us) / 1000U : 0U;
    s_record.startup_elapsed_ms = elapsed_ms > UINT32_MAX ? UINT32_MAX :
        static_cast<uint32_t>(elapsed_ms);
    copy_text(s_record.stage, sizeof(s_record.stage), initial_stage);
    copy_text(s_record.task, sizeof(s_record.task), "main");
    copy_text(s_record.stage_status, sizeof(s_record.stage_status), "enter");
    Participant *main_participant = participant_for("main");
    main_participant->sequence = s_record.sequence;
    copy_text(main_participant->stage, sizeof(main_participant->stage),
              initial_stage);
    copy_text(main_participant->status, sizeof(main_participant->status),
              "enter");
    sample_resources("main");
    const bool saved = commit_record(handle);
    sample_resources("main");
    nvs_close(handle);
    if (!saved) s_active = false;
    unlock_writer();
    return saved;
}

extern "C" bool coffee_startup_diagnostics_begin(void) {
    return begin_record("data_plane_start_entered");
}

extern "C" void coffee_startup_diagnostics_begin_early(void) {
    (void)begin_record("mp_init_complete");
}

static const char *candidate_compile_module(const char *filename) {
    if (!s_active || s_record.trial_active == 0U || filename == nullptr) {
        return nullptr;
    }
    static const char prefix[] = "/flash/releases/";
    const size_t prefix_length = sizeof(prefix) - 1U;
    const size_t release_length = strlen(s_record.release_id);
    if (release_length != 64U || strncmp(filename, prefix, prefix_length) != 0 ||
        strncmp(filename + prefix_length, s_record.release_id,
                release_length) != 0 ||
        filename[prefix_length + release_length] != '/') {
        return nullptr;
    }
    const char *relative = filename + prefix_length + release_length;
    if (strcmp(relative, "/controller/boot.py") == 0) return "boot";
    if (strcmp(relative, "/controller/main.py") == 0) return "main";
    return nullptr;
}

extern "C" bool coffee_startup_diagnostics_compile_enter(
    const char *filename) {
    const char *module = candidate_compile_module(filename);
    if (module == nullptr) return false;
    if (strcmp(module, "boot") == 0 &&
        strcmp(s_record.release_payload_path, "unobserved") == 0) {
        copy_text(s_record.release_payload_path,
                  sizeof(s_record.release_payload_path), "cache_hit");
        update_record("release_install_cache_hit", "main", "ok", nullptr,
                      nullptr);
    }
    update_record(strcmp(module, "boot") == 0 ?
                      "controller_boot_compile_enter" :
                      "controller_main_compile_enter",
                  "main", "enter", nullptr, nullptr);
    return true;
}

extern "C" void coffee_startup_diagnostics_compile_return(
    const char *filename) {
    const char *module = candidate_compile_module(filename);
    if (module == nullptr) return;
    update_record(strcmp(module, "boot") == 0 ?
                      "controller_boot_compile_return" :
                      "controller_main_compile_return",
                  "main", "ok", nullptr, nullptr);
}

extern "C" void coffee_startup_diagnostics_release_payload_cold(void) {
    if (!s_active || s_record.trial_active == 0U ||
        strcmp(s_record.release_payload_path, "unobserved") != 0) return;
    copy_text(s_record.release_payload_path,
              sizeof(s_record.release_payload_path), "cold");
    update_record("release_payload_cold_install", "main", "enter", nullptr,
                  nullptr);
}

extern "C" void coffee_startup_diagnostics_checkpoint(
    const char *stage, const char *task, const char *stage_status,
    const char *error) {
    update_record(stage, task, stage_status, error, nullptr);
}

extern "C" void coffee_startup_diagnostics_worker(
    const char *stage, const char *task, const char *status, const char *error) {
    if (!stage || __atomic_load_n(&s_reserved, __ATOMIC_RELAXED) >= kWorkerStages) return;
    const uint32_t index = __atomic_fetch_add(&s_reserved, 1U, __ATOMIC_RELAXED);
    if (index >= kWorkerStages) return;
    WorkerStage &slot = s_workers[index];
    slot.stack_free = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    slot.task = task;
    slot.status = status;
    slot.error = error;
    __atomic_store_n(&slot.stage, stage, __ATOMIC_RELEASE);
}

extern "C" void coffee_startup_diagnostics_flush(void) {
    if (!lock_writer()) return;
    if (s_active) flush_locked();
    unlock_writer();
}

extern "C" void coffee_startup_diagnostics_started(void) {
    update_record("data_plane_start_returned", "main", "ok", nullptr,
                  "started");
}

extern "C" void coffee_startup_diagnostics_fail(const char *stage,
                                                 const char *task,
                                                 const char *error) {
    update_record(stage, task, "failed", error, "failed");
}

extern "C" void coffee_startup_diagnostics_confirmed(void) {
    update_record("application_health_confirmed", "main", "ok", nullptr,
                  "confirmed", true);
}

#ifdef COFFEE_STARTUP_DIAGNOSTICS_TESTING
extern "C" void coffee_startup_diagnostics_test_reset_runtime(void) {
    s_active = false;
    s_mutex = nullptr;
    s_started_us = 0U;
    memset(&s_record, 0, sizeof(s_record));
    memset(s_json, 0, sizeof(s_json));
    memset(s_workers, 0, sizeof(s_workers));
    s_reserved = s_flushed = 0;
}
#endif
