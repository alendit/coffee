#ifndef COFFEE_PANIC_RECORD_H
#define COFFEE_PANIC_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_PANIC_RTC_ADDRESS 0x50001C00U
#define COFFEE_PANIC_RTC_BYTES 1024U
#define COFFEE_PANIC_CONTEXT_BYTES 256U
#define COFFEE_PANIC_RECORD_BYTES 384U
#define COFFEE_PANIC_RECORD_COUNT 2U
#define COFFEE_PANIC_POC_ID_LENGTH 64U
#define COFFEE_PANIC_POC_SLOT_COUNT 2U

#define COFFEE_PANIC_CONTEXT_MAGIC 0x43504358U
#define COFFEE_PANIC_CONTEXT_TRIAL_GENERATION_OFFSET 0U
#define COFFEE_PANIC_CONTEXT_TRIAL_SLOT_OFFSET 4U
#define COFFEE_PANIC_RECORD_MAGIC 0x43504E52U
#define COFFEE_PANIC_COMMIT_MAGIC 0x434F4D54U
#define COFFEE_PANIC_WRITING_MAGIC 0x57524954U
#define COFFEE_PANIC_SCHEMA 1U

/* Optional versioned extension stored inside the existing record reserve. */
#define COFFEE_PANIC_EXTENSION_MAGIC 0x43504558U
#define COFFEE_PANIC_EXTENSION_MARKER 0xA5U
#define COFFEE_PANIC_EXTENSION_VERSION 1U
#define COFFEE_PANIC_EXTENSION_V1_BYTES 117U
#define COFFEE_PANIC_EXTENSION_MARKER_OFFSET 0U
#define COFFEE_PANIC_EXTENSION_MAGIC_OFFSET 1U
#define COFFEE_PANIC_EXTENSION_VERSION_OFFSET 5U
#define COFFEE_PANIC_EXTENSION_LENGTH_OFFSET 7U
#define COFFEE_PANIC_EXTENSION_FLAGS_OFFSET 9U
#define COFFEE_PANIC_EXTENSION_REGISTERS_OFFSET 13U
#define COFFEE_PANIC_EXTENSION_QUEUE_OFFSET 69U
#define COFFEE_PANIC_EXTENSION_QUEUE_HANDLE_OFFSET 0U
#define COFFEE_PANIC_EXTENSION_QUEUE_ITEM_SIZE_OFFSET 4U
#define COFFEE_PANIC_EXTENSION_QUEUE_HEAD_OFFSET 8U
#define COFFEE_PANIC_EXTENSION_QUEUE_WRITE_TO_OFFSET 12U
#define COFFEE_PANIC_EXTENSION_QUEUE_ITEM_SOURCE_OFFSET 16U
#define COFFEE_PANIC_EXTENSION_QUEUE_TASK_OFFSET 20U
#define COFFEE_PANIC_EXTENSION_QUEUE_CALLER_PC_OFFSET 24U
#define COFFEE_PANIC_EXTENSION_QUEUE_TYPE_OFFSET 28U
#define COFFEE_PANIC_EXTENSION_QUEUE_LENGTH_OFFSET 32U
#define COFFEE_PANIC_EXTENSION_QUEUE_WAITING_OFFSET 36U
#define COFFEE_PANIC_EXTENSION_QUEUE_COPY_POSITION_OFFSET 40U
#define COFFEE_PANIC_EXTENSION_QUEUE_READ_FROM_OFFSET 44U

#define COFFEE_PANIC_EXTENSION_FLAG_REGISTERS 0x00000001U
#define COFFEE_PANIC_EXTENSION_FLAG_QUEUE_COPY_FAULT 0x00000002U
#define COFFEE_PANIC_EXTENSION_TIMEOUT_VERSION 2U
#define COFFEE_PANIC_EXTENSION_TIMEOUT_BYTES 26U
#define COFFEE_PANIC_EXTENSION_FLAG_BOOT_TIMEOUT 0x00000004U
#define COFFEE_PANIC_EXTENSION_ABORT_VERSION 3U
#define COFFEE_PANIC_EXTENSION_ABORT_BYTES 129U
#define COFFEE_PANIC_EXTENSION_FLAG_ABORT_CONTEXT 0x00000008U
#define COFFEE_PANIC_EXTENSION_FLAG_ABORT_MESSAGE_TRUNCATED 0x00000010U
#define COFFEE_PANIC_EXTENSION_FLAG_ABORT_LIBC_ORIGIN 0x00000020U
#define COFFEE_PANIC_EXTENSION_ABORT_UPTIME_OFFSET 69U
#define COFFEE_PANIC_EXTENSION_ABORT_CALLER_PC_OFFSET 77U
#define COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_OFFSET 81U
#define COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_BYTES 48U
#define COFFEE_PANIC_EXTENSION_CALLERS_VERSION 4U
#define COFFEE_PANIC_EXTENSION_CALLERS_BYTES 129U
#define COFFEE_PANIC_EXTENSION_FLAG_CALLERS 0x00000040U
#define COFFEE_PANIC_EXTENSION_CALLERS_OFFSET 69U
#define COFFEE_PANIC_EXTENSION_CALLERS_CAPACITY 12U
#define COFFEE_PANIC_EXTENSION_CALLERS_COUNT_OFFSET 117U
#define COFFEE_PANIC_EXTENSION_CALLERS_UPTIME_OFFSET 121U
#define COFFEE_PANIC_EXTENSION_TIMEOUT_GENERATION_OFFSET 13U
#define COFFEE_PANIC_EXTENSION_TIMEOUT_ELAPSED_MS_OFFSET 17U
#define COFFEE_PANIC_EXTENSION_TIMEOUT_DEADLINE_MS_OFFSET 21U
#define COFFEE_PANIC_EXTENSION_TIMEOUT_SLOT_OFFSET 25U

#define COFFEE_PANIC_FLAG_ABORT 0x00000001U
#define COFFEE_PANIC_FLAG_BOOT_TIMEOUT 0x00000002U
#define COFFEE_PANIC_ABORT_ORIGIN_ESP_SYSTEM 0U
#define COFFEE_PANIC_ABORT_ORIGIN_LIBC 1U
#define COFFEE_PANIC_BOOT_TIMEOUT_EXCEPTION 0xFFFFFFFEU
#define COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE 0x00000001U
#define COFFEE_PANIC_CONTEXT_FLAG_RUNNING 0x00000002U

typedef struct {
    uint32_t magic;
    uint16_t schema;
    uint16_t size_bytes;
    uint32_t generation;
    uint32_t checksum;
    uint32_t commit;
    uint32_t flags;
    char transaction_id[65];
    char release_id[65];
    char runtime_id[33];
    char firmware_version[24];
    uint8_t reserved[45];
} coffee_panic_context_t;

typedef struct {
    uint32_t magic;
    uint16_t schema;
    uint16_t size_bytes;
    uint32_t sequence;
    uint32_t checksum;
    uint32_t commit;
    uint32_t flags;
    uint32_t core;
    uint32_t exception;
    uint32_t pc;
    uint32_t sp;
    uint32_t a0;
    uint32_t ps;
    uint32_t exccause;
    uint32_t excvaddr;
    uint32_t address;
    uint32_t sar;
    uint32_t context_generation;
    char transaction_id[65];
    char release_id[65];
    char runtime_id[33];
    char firmware_version[24];
    uint8_t reserved[129];
} coffee_panic_record_t;

typedef struct {
    coffee_panic_context_t context;
    /* One first-valid slot per ESP32-S3 core keeps simultaneous panics disjoint. */
    coffee_panic_record_t records[COFFEE_PANIC_RECORD_COUNT];
} coffee_panic_region_t;

#ifdef __cplusplus
extern "C" {
#endif

extern volatile coffee_panic_region_t coffee_panic_region;

bool coffee_panic_record_set_candidate(const char *transaction_id,
                                       const char *release_id);
bool coffee_panic_record_set_candidate_trial(
    const char *transaction_id, const char *release_id,
    uint32_t trial_poc_generation, uint8_t trial_poc_slot);
bool coffee_panic_record_candidate_snapshot(
    const char *expected_release_id, char *transaction_id,
    size_t transaction_capacity, uint32_t *trial_poc_generation,
    uint8_t *trial_poc_slot);
bool coffee_panic_record_boot_timeout(uint32_t elapsed_ms,
                                      uint32_t deadline_ms);
bool coffee_panic_record_set_running(const char *release_id,
                                     const char *runtime_id,
                                     const char *firmware_version);
void coffee_panic_record_prepare_boot(void);
void coffee_panic_record_capture(uint32_t core, uint32_t exception,
                                 uint32_t flags, uint32_t pc, uint32_t sp,
                                 uint32_t a0, uint32_t ps,
                                 uint32_t exccause, uint32_t excvaddr,
                                 uint32_t address, uint32_t sar);
void coffee_panic_record_capture_with_registers(
    uint32_t core, uint32_t exception, uint32_t flags, uint32_t pc,
    uint32_t sp, uint32_t a0, uint32_t ps, uint32_t exccause,
    uint32_t excvaddr, uint32_t address, uint32_t sar,
    const void *a2_a15_bytes);
/* Stage the libc callsite or immediate esp_system_abort caller and details. */
void coffee_panic_record_abort_context(uint32_t core, uint32_t caller_pc,
                                       const char *message, uint32_t origin);
void coffee_panic_record_queue_copy_fault(
    uint32_t core, uint32_t queue_handle, uint32_t item_size,
    uint32_t pc_head, uint32_t pc_write_to, uint32_t item_source,
    uint32_t task_handle, uint32_t caller_pc, uint32_t queue_type,
    uint32_t queue_length, uint32_t messages_waiting,
    uint32_t copy_position, uint32_t pc_read_from);
/* Retain the bounded PCs already validated by the IDF panic stack walker. */
void coffee_panic_record_callers(uint32_t core, uint32_t fault_pc,
                                  const uint32_t *pcs, size_t count);
/* SP is recorded as a scalar; the panic path never dereferences raw stack data. */
const uint8_t *coffee_panic_record_snapshot(size_t *size_bytes);

#ifdef __cplusplus
}
#endif

#endif
