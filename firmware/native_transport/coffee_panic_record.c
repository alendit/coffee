#include "coffee_panic_record.h"

#include "esp_attr.h"
#include "esp_timer.h"

#include <stddef.h>
#include <string.h>

_Static_assert(sizeof(coffee_panic_context_t) == COFFEE_PANIC_CONTEXT_BYTES,
               "panic context ABI must remain 256 bytes");
_Static_assert(sizeof(coffee_panic_record_t) == COFFEE_PANIC_RECORD_BYTES,
               "panic record ABI must remain 384 bytes");
_Static_assert(sizeof(coffee_panic_region_t) == COFFEE_PANIC_RTC_BYTES,
               "panic RTC reservation must remain 1024 bytes");
_Static_assert(offsetof(coffee_panic_context_t, checksum) == 12U,
               "panic context checksum offset changed");
_Static_assert(offsetof(coffee_panic_record_t, checksum) == 12U,
               "panic record checksum offset changed");
_Static_assert(offsetof(coffee_panic_record_t, reserved) == 255U,
               "panic record extension offset changed");
_Static_assert(COFFEE_PANIC_EXTENSION_REGISTERS_OFFSET + 56U ==
                   COFFEE_PANIC_EXTENSION_QUEUE_OFFSET,
               "panic register extension layout changed");
_Static_assert(COFFEE_PANIC_EXTENSION_QUEUE_OFFSET + 48U ==
                   COFFEE_PANIC_EXTENSION_V1_BYTES,
               "panic record extension v1 size changed");
_Static_assert(COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_OFFSET +
                   COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_BYTES ==
                   COFFEE_PANIC_EXTENSION_ABORT_BYTES,
               "panic abort extension layout changed");
_Static_assert(COFFEE_PANIC_EXTENSION_REGISTERS_OFFSET + 56U ==
                   COFFEE_PANIC_EXTENSION_ABORT_UPTIME_OFFSET &&
                   COFFEE_PANIC_EXTENSION_ABORT_UPTIME_OFFSET + 8U ==
                   COFFEE_PANIC_EXTENSION_ABORT_CALLER_PC_OFFSET &&
                   COFFEE_PANIC_EXTENSION_ABORT_CALLER_PC_OFFSET + 4U ==
                   COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_OFFSET,
               "panic abort fields overlap");
_Static_assert(COFFEE_PANIC_EXTENSION_V1_BYTES <= 129U,
               "panic record extension exceeds reserved bytes");

#if defined(COFFEE_PANIC_RECORD_HOST_TEST)
#define COFFEE_PANIC_RTC_ATTR __attribute__((used, aligned(4)))
#else
#define COFFEE_PANIC_RTC_ATTR \
    __attribute__((section(".coffee_panic_rtc"), used, aligned(4)))
#endif

volatile coffee_panic_region_t coffee_panic_region COFFEE_PANIC_RTC_ATTR = {0};

static void IRAM_ATTR panic_memory_barrier(void) {
#if defined(__XTENSA__)
    __asm__ __volatile__("memw" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static uint16_t IRAM_ATTR extension_read_u16(
    volatile const uint8_t *bytes, size_t offset) {
    return (uint16_t)bytes[offset] |
           (uint16_t)((uint16_t)bytes[offset + 1U] << 8);
}

static uint32_t IRAM_ATTR extension_read_u32(
    volatile const uint8_t *bytes, size_t offset) {
    return (uint32_t)bytes[offset] |
           ((uint32_t)bytes[offset + 1U] << 8) |
           ((uint32_t)bytes[offset + 2U] << 16) |
           ((uint32_t)bytes[offset + 3U] << 24);
}

static void IRAM_ATTR extension_write_u16(volatile uint8_t *bytes,
                                          size_t offset, uint16_t value) {
    bytes[offset] = (uint8_t)value;
    bytes[offset + 1U] = (uint8_t)(value >> 8);
}

static void IRAM_ATTR extension_write_u32(volatile uint8_t *bytes,
                                          size_t offset, uint32_t value) {
    bytes[offset] = (uint8_t)value;
    bytes[offset + 1U] = (uint8_t)(value >> 8);
    bytes[offset + 2U] = (uint8_t)(value >> 16);
    bytes[offset + 3U] = (uint8_t)(value >> 24);
}

static uint32_t IRAM_ATTR context_trial_poc_generation(
    volatile const coffee_panic_context_t *context) {
    return extension_read_u32(context->reserved,
        COFFEE_PANIC_CONTEXT_TRIAL_GENERATION_OFFSET);
}

static uint8_t IRAM_ATTR context_trial_poc_slot(
    volatile const coffee_panic_context_t *context) {
    return context->reserved[COFFEE_PANIC_CONTEXT_TRIAL_SLOT_OFFSET];
}

static bool IRAM_ATTR extension_header_matches(
    volatile const uint8_t *reserved, uint16_t version, uint16_t length,
    uint32_t required_flag) {
    return reserved[COFFEE_PANIC_EXTENSION_MARKER_OFFSET] ==
               COFFEE_PANIC_EXTENSION_MARKER &&
           extension_read_u32(reserved, COFFEE_PANIC_EXTENSION_MAGIC_OFFSET) ==
               COFFEE_PANIC_EXTENSION_MAGIC &&
           extension_read_u16(reserved,
               COFFEE_PANIC_EXTENSION_VERSION_OFFSET) ==
               version &&
           extension_read_u16(reserved,
               COFFEE_PANIC_EXTENSION_LENGTH_OFFSET) ==
               length &&
           (extension_read_u32(reserved,
               COFFEE_PANIC_EXTENSION_FLAGS_OFFSET) &
            required_flag) != 0U;
}

static bool IRAM_ATTR extension_pending(
    volatile const uint8_t *reserved) {
    return extension_header_matches(reserved, COFFEE_PANIC_EXTENSION_VERSION,
               COFFEE_PANIC_EXTENSION_V1_BYTES,
               COFFEE_PANIC_EXTENSION_FLAG_QUEUE_COPY_FAULT) ||
           extension_header_matches(reserved,
               COFFEE_PANIC_EXTENSION_ABORT_VERSION,
               COFFEE_PANIC_EXTENSION_ABORT_BYTES,
               COFFEE_PANIC_EXTENSION_FLAG_ABORT_CONTEXT);
}

static void IRAM_ATTR extension_clear(volatile uint8_t *reserved) {
    for (size_t index = 0; index < 129U; ++index) reserved[index] = 0U;
}

static void IRAM_ATTR extension_begin_layout(volatile uint8_t *reserved,
                                             uint16_t version,
                                             uint16_t length,
                                             uint32_t flags) {
    extension_clear(reserved);
    extension_write_u32(reserved, COFFEE_PANIC_EXTENSION_MAGIC_OFFSET,
                        COFFEE_PANIC_EXTENSION_MAGIC);
    extension_write_u16(reserved, COFFEE_PANIC_EXTENSION_VERSION_OFFSET,
                        version);
    extension_write_u16(reserved, COFFEE_PANIC_EXTENSION_LENGTH_OFFSET,
                        length);
    extension_write_u32(reserved, COFFEE_PANIC_EXTENSION_FLAGS_OFFSET,
                        flags);
}

static void IRAM_ATTR extension_begin_abort(
    volatile uint8_t *reserved, uint64_t uptime_us, uint32_t caller_pc,
    const char *message, uint32_t origin) {
    uint32_t flags = COFFEE_PANIC_EXTENSION_FLAG_ABORT_CONTEXT;
    if (origin == COFFEE_PANIC_ABORT_ORIGIN_LIBC)
        flags |= COFFEE_PANIC_EXTENSION_FLAG_ABORT_LIBC_ORIGIN;
    extension_begin_layout(reserved, COFFEE_PANIC_EXTENSION_ABORT_VERSION,
                           COFFEE_PANIC_EXTENSION_ABORT_BYTES, flags);
    size_t message_length = 0U;
    if (message != NULL) {
        while (message_length + 1U <
                   COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_BYTES &&
               message[message_length] != '\0') {
            reserved[COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_OFFSET +
                     message_length] = (uint8_t)message[message_length];
            ++message_length;
        }
    }
    const bool message_truncated = message != NULL &&
        message_length + 1U == COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_BYTES &&
        message[message_length] != '\0';
    reserved[COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_OFFSET + message_length] = 0U;
    if (message_truncated)
        extension_write_u32(reserved, COFFEE_PANIC_EXTENSION_FLAGS_OFFSET,
            flags | COFFEE_PANIC_EXTENSION_FLAG_ABORT_MESSAGE_TRUNCATED);
    extension_write_u32(reserved, COFFEE_PANIC_EXTENSION_ABORT_UPTIME_OFFSET,
                        (uint32_t)uptime_us);
    extension_write_u32(reserved,
        COFFEE_PANIC_EXTENSION_ABORT_UPTIME_OFFSET + 4U,
        (uint32_t)(uptime_us >> 32));
    extension_write_u32(reserved,
        COFFEE_PANIC_EXTENSION_ABORT_CALLER_PC_OFFSET, caller_pc);
    panic_memory_barrier();
    reserved[COFFEE_PANIC_EXTENSION_MARKER_OFFSET] =
        COFFEE_PANIC_EXTENSION_MARKER;
    panic_memory_barrier();
}

static void IRAM_ATTR extension_write_registers(
    volatile uint8_t *reserved, const void *a2_a15_bytes) {
    if (a2_a15_bytes == NULL) return;
    const uint8_t *register_bytes = (const uint8_t *)a2_a15_bytes;
    for (size_t index = 0; index < 14U; ++index) {
        const size_t source_offset = index * 4U;
        const uint32_t value = (uint32_t)register_bytes[source_offset] |
            ((uint32_t)register_bytes[source_offset + 1U] << 8) |
            ((uint32_t)register_bytes[source_offset + 2U] << 16) |
            ((uint32_t)register_bytes[source_offset + 3U] << 24);
        extension_write_u32(reserved,
            COFFEE_PANIC_EXTENSION_REGISTERS_OFFSET + source_offset, value);
    }
    extension_write_u32(reserved, COFFEE_PANIC_EXTENSION_FLAGS_OFFSET,
        extension_read_u32(reserved, COFFEE_PANIC_EXTENSION_FLAGS_OFFSET) |
        COFFEE_PANIC_EXTENSION_FLAG_REGISTERS);
}

static uint32_t IRAM_ATTR checksum_bytes(volatile const uint8_t *bytes,
                                         size_t length) {
    uint32_t hash = 2166136261U;
    for (size_t index = 0; index < length; ++index) {
        uint8_t value = bytes[index];
        if ((index >= 12U && index < 20U)) value = 0U;
        hash = (hash ^ value) * 16777619U;
    }
    return hash;
}

static bool IRAM_ATTR field_terminated(volatile const char *value,
                                       size_t capacity,
                                       size_t *length_out) {
    for (size_t index = 0; index < capacity; ++index) {
        unsigned char character = (unsigned char)value[index];
        if (character == 0U) {
            if (length_out != NULL) *length_out = index;
            return true;
        }
        if (character < 0x20U || character > 0x7EU) return false;
    }
    return false;
}

static bool IRAM_ATTR context_valid(void) {
    volatile const coffee_panic_context_t *context = &coffee_panic_region.context;
    size_t transaction_length = 0U;
    size_t release_length = 0U;
    size_t runtime_length = 0U;
    size_t version_length = 0U;
    if (context->magic != COFFEE_PANIC_CONTEXT_MAGIC ||
        context->schema != COFFEE_PANIC_SCHEMA ||
        context->size_bytes != COFFEE_PANIC_CONTEXT_BYTES ||
        context->commit != COFFEE_PANIC_COMMIT_MAGIC ||
        context->checksum != checksum_bytes(
            (volatile const uint8_t *)context, sizeof(*context))) {
        return false;
    }
    if (!field_terminated(context->transaction_id,
                          sizeof(context->transaction_id),
                          &transaction_length) ||
        !field_terminated(context->release_id, sizeof(context->release_id),
                          &release_length) ||
        !field_terminated(context->runtime_id, sizeof(context->runtime_id),
                          &runtime_length) ||
        !field_terminated(context->firmware_version,
                          sizeof(context->firmware_version), &version_length)) {
        return false;
    }
    if (context_trial_poc_generation(context) != 0U &&
        ((context->flags & COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE) == 0U ||
         context_trial_poc_slot(context) >= COFFEE_PANIC_POC_SLOT_COUNT)) {
        return false;
    }
    return (transaction_length == 0U || transaction_length == 64U) &&
           (release_length == 0U || release_length == 64U) &&
           runtime_length <= 32U && version_length <= 23U;
}

static bool IRAM_ATTR record_valid(volatile const coffee_panic_record_t *record) {
    size_t transaction_length = 0U;
    size_t release_length = 0U;
    size_t runtime_length = 0U;
    size_t version_length = 0U;
    if (record->magic != COFFEE_PANIC_RECORD_MAGIC ||
        record->schema != COFFEE_PANIC_SCHEMA ||
        record->size_bytes != COFFEE_PANIC_RECORD_BYTES ||
        record->commit != COFFEE_PANIC_COMMIT_MAGIC ||
        record->checksum != checksum_bytes((volatile const uint8_t *)record,
                                           sizeof(*record))) {
        return false;
    }
    if (!field_terminated(record->transaction_id,
                          sizeof(record->transaction_id),
                          &transaction_length) ||
        !field_terminated(record->release_id, sizeof(record->release_id),
                          &release_length) ||
        !field_terminated(record->runtime_id, sizeof(record->runtime_id),
                          &runtime_length) ||
        !field_terminated(record->firmware_version,
                          sizeof(record->firmware_version), &version_length)) {
        return false;
    }
    return (transaction_length == 0U || transaction_length == 64U) &&
           (release_length == 0U || release_length == 64U) &&
           runtime_length <= 32U && version_length <= 23U;
}

static bool copy_text(volatile char *destination, size_t capacity,
                      const char *source, size_t minimum_length,
                      size_t maximum_length) {
    size_t length = 0U;
    if (source != NULL) {
        while (length < capacity && source[length] != '\0') {
            unsigned char character = (unsigned char)source[length];
            if (character < 0x20U || character > 0x7EU) return false;
            ++length;
        }
        if (length == capacity) return false;
    }
    if (length < minimum_length || length > maximum_length) return false;
    for (size_t index = 0; index < capacity; ++index) {
        destination[index] = index < length ? source[index] : '\0';
    }
    return true;
}

void IRAM_ATTR coffee_panic_record_abort_context(uint32_t core,
                                                uint32_t caller_pc,
                                                const char *message,
                                                uint32_t origin) {
    if (core >= COFFEE_PANIC_RECORD_COUNT ||
        origin > COFFEE_PANIC_ABORT_ORIGIN_LIBC) return;
    volatile coffee_panic_record_t *slot = &coffee_panic_region.records[core];
    if (record_valid(slot) || slot->commit == COFFEE_PANIC_WRITING_MAGIC) return;
    volatile uint8_t *extension = slot->reserved;
    if (extension_pending(extension)) return;
    const int64_t timer_us = esp_timer_get_time();
    extension_begin_abort(extension, (uint64_t)timer_us, caller_pc, message,
                          origin);
}

static bool context_has_same_release(const char *release_id) {
    if (!context_valid()) return false;
    for (size_t index = 0; index < 65U; ++index) {
        if (coffee_panic_region.context.release_id[index] != release_id[index]) {
            return false;
        }
        if (release_id[index] == '\0') return true;
    }
    return false;
}

static void context_write(const char *transaction_id,
                          const char *release_id,
                          const char *runtime_id,
                          const char *firmware_version,
                          uint32_t flags, uint32_t trial_poc_generation,
                          uint8_t trial_poc_slot) {
    volatile coffee_panic_context_t *context = &coffee_panic_region.context;
    uint32_t generation = context_valid() ? context->generation + 1U : 1U;
    if (generation == 0U) generation = 1U;
    context->commit = 0U;
    panic_memory_barrier();
    context->magic = COFFEE_PANIC_CONTEXT_MAGIC;
    context->schema = COFFEE_PANIC_SCHEMA;
    context->size_bytes = COFFEE_PANIC_CONTEXT_BYTES;
    context->generation = generation;
    context->checksum = 0U;
    context->flags = flags;
    bool valid = copy_text(context->transaction_id,
                           sizeof(context->transaction_id), transaction_id,
                           0U, 64U) &&
                 copy_text(context->release_id, sizeof(context->release_id),
                           release_id, 64U, 64U) &&
                 copy_text(context->runtime_id, sizeof(context->runtime_id),
                           runtime_id, 0U, 32U) &&
                 copy_text(context->firmware_version,
                           sizeof(context->firmware_version), firmware_version,
                           0U, 23U);
    if (!valid) {
        context->commit = 0U;
        return;
    }
    for (size_t index = 0; index < sizeof(context->reserved); ++index) {
        context->reserved[index] = 0U;
    }
    extension_write_u32(context->reserved,
        COFFEE_PANIC_CONTEXT_TRIAL_GENERATION_OFFSET,
        trial_poc_generation);
    context->reserved[COFFEE_PANIC_CONTEXT_TRIAL_SLOT_OFFSET] =
        trial_poc_slot;
    context->checksum = checksum_bytes((volatile const uint8_t *)context,
                                       sizeof(*context));
    panic_memory_barrier();
    context->commit = COFFEE_PANIC_COMMIT_MAGIC;
    panic_memory_barrier();
}

bool coffee_panic_record_set_candidate(const char *transaction_id,
                                       const char *release_id) {
    if (transaction_id == NULL || release_id == NULL) return false;
    size_t transaction_length = 0U;
    size_t release_length = 0U;
    while (transaction_length < 65U && transaction_id[transaction_length] != '\0') {
        ++transaction_length;
    }
    while (release_length < 65U && release_id[release_length] != '\0') {
        ++release_length;
    }
    if (transaction_length != 64U || release_length != 64U) return false;
    context_write(transaction_id, release_id, NULL, NULL,
                  COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE, 0U, UINT8_MAX);
    return context_valid();
}

bool coffee_panic_record_set_candidate_trial(
    const char *transaction_id, const char *release_id,
    uint32_t trial_poc_generation, uint8_t trial_poc_slot) {
    if (transaction_id == NULL || release_id == NULL ||
        trial_poc_generation == 0U ||
        trial_poc_slot >= COFFEE_PANIC_POC_SLOT_COUNT) return false;
    size_t transaction_length = 0U;
    size_t release_length = 0U;
    while (transaction_length < 65U && transaction_id[transaction_length] != '\0') {
        ++transaction_length;
    }
    while (release_length < 65U && release_id[release_length] != '\0') {
        ++release_length;
    }
    if (transaction_length != 64U || release_length != 64U) return false;
    context_write(transaction_id, release_id, NULL, NULL,
                  COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE,
                  trial_poc_generation, trial_poc_slot);
    return context_valid();
}

bool coffee_panic_record_candidate_snapshot(
    const char *expected_release_id, char *transaction_id,
    size_t transaction_capacity, uint32_t *trial_poc_generation,
    uint8_t *trial_poc_slot) {
    if (expected_release_id == NULL || !context_valid() ||
        (transaction_id != NULL && transaction_capacity < 65U)) return false;
    volatile const coffee_panic_context_t *context = &coffee_panic_region.context;
    if ((context->flags & COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE) == 0U ||
        context->transaction_id[0] == '\0') {
        return false;
    }
    bool release_matches = true;
    for (size_t index = 0; index < 65U; ++index) {
        if (context->release_id[index] != expected_release_id[index]) {
            release_matches = false;
            break;
        }
        if (expected_release_id[index] == '\0') break;
    }
    if (!release_matches) return false;
    if (transaction_id != NULL) {
        for (size_t index = 0; index < 65U; ++index) {
            transaction_id[index] = context->transaction_id[index];
        }
    }
    if (trial_poc_generation != NULL) {
        *trial_poc_generation = context_trial_poc_generation(context);
    }
    if (trial_poc_slot != NULL) {
        *trial_poc_slot = context_trial_poc_generation(context) == 0U ||
                          context_trial_poc_slot(context) >=
                              COFFEE_PANIC_POC_SLOT_COUNT ?
            UINT8_MAX : context_trial_poc_slot(context);
    }
    return transaction_id == NULL ||
           (transaction_id[64] == '\0' &&
            strlen(transaction_id) == COFFEE_PANIC_POC_ID_LENGTH);
}

void coffee_panic_record_prepare_boot(void) {
    for (size_t index = 0; index < COFFEE_PANIC_RECORD_COUNT; ++index) {
        volatile coffee_panic_record_t *record = &coffee_panic_region.records[index];
        if (!record_valid(record)) {
            if (record->commit == COFFEE_PANIC_WRITING_MAGIC) {
                record->commit = 0U;
            }
            extension_clear(record->reserved);
        }
    }
    panic_memory_barrier();
}

bool coffee_panic_record_set_running(const char *release_id,
                                     const char *runtime_id,
                                     const char *firmware_version) {
    if (release_id == NULL || runtime_id == NULL || firmware_version == NULL) {
        return false;
    }
    size_t release_length = 0U;
    while (release_length < 65U && release_id[release_length] != '\0') {
        ++release_length;
    }
    if (release_length != 64U) return false;
    coffee_panic_record_prepare_boot();
    char transaction_id[65] = {0};
    uint32_t flags = COFFEE_PANIC_CONTEXT_FLAG_RUNNING;
    if (context_has_same_release(release_id)) {
        for (size_t index = 0; index < sizeof(transaction_id); ++index) {
            transaction_id[index] = coffee_panic_region.context.transaction_id[index];
        }
        if (transaction_id[0] != '\0') {
            flags |= coffee_panic_region.context.flags &
                     COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE;
        }
    }
    uint32_t trial_poc_generation = 0U;
    uint8_t trial_poc_slot = UINT8_MAX;
    if (context_has_same_release(release_id) &&
        (flags & COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE) != 0U) {
        trial_poc_generation =
            context_trial_poc_generation(&coffee_panic_region.context);
        trial_poc_slot = context_trial_poc_slot(&coffee_panic_region.context);
    }
    context_write(transaction_id, release_id, runtime_id, firmware_version,
                  flags, trial_poc_generation, trial_poc_slot);
    return context_valid();
}

static void IRAM_ATTR copy_record_identity(
    volatile coffee_panic_record_t *record,
    volatile const coffee_panic_context_t *context) {
    for (size_t index = 0; index < sizeof(record->transaction_id); ++index) {
        record->transaction_id[index] = context->transaction_id[index];
    }
    for (size_t index = 0; index < sizeof(record->release_id); ++index) {
        record->release_id[index] = context->release_id[index];
    }
    for (size_t index = 0; index < sizeof(record->runtime_id); ++index) {
        record->runtime_id[index] = context->runtime_id[index];
    }
    for (size_t index = 0; index < sizeof(record->firmware_version); ++index) {
        record->firmware_version[index] = context->firmware_version[index];
    }
}

static bool IRAM_ATTR record_has_candidate_identity(
    volatile const coffee_panic_record_t *record,
    volatile const coffee_panic_context_t *context) {
    for (size_t index = 0; index < sizeof(record->transaction_id); ++index) {
        if (record->transaction_id[index] != context->transaction_id[index]) {
            return false;
        }
        if (context->transaction_id[index] == '\0') break;
    }
    for (size_t index = 0; index < sizeof(record->release_id); ++index) {
        if (record->release_id[index] != context->release_id[index]) return false;
        if (context->release_id[index] == '\0') break;
    }
    return true;
}

static bool IRAM_ATTR timeout_extension_matches(
    volatile const coffee_panic_record_t *record, uint32_t generation) {
    volatile const uint8_t *extension = record->reserved;
    return extension_header_matches(extension,
               COFFEE_PANIC_EXTENSION_TIMEOUT_VERSION,
               COFFEE_PANIC_EXTENSION_TIMEOUT_BYTES,
               COFFEE_PANIC_EXTENSION_FLAG_BOOT_TIMEOUT) &&
           extension_read_u32(
               extension, COFFEE_PANIC_EXTENSION_TIMEOUT_GENERATION_OFFSET) ==
               generation;
}

static void IRAM_ATTR extension_write_boot_timeout(
    volatile uint8_t *extension, uint32_t generation, uint32_t elapsed_ms,
    uint32_t deadline_ms, uint8_t candidate_slot) {
    extension_begin_layout(extension, COFFEE_PANIC_EXTENSION_TIMEOUT_VERSION,
        COFFEE_PANIC_EXTENSION_TIMEOUT_BYTES,
        COFFEE_PANIC_EXTENSION_FLAG_BOOT_TIMEOUT);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_TIMEOUT_GENERATION_OFFSET, generation);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_TIMEOUT_ELAPSED_MS_OFFSET, elapsed_ms);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_TIMEOUT_DEADLINE_MS_OFFSET, deadline_ms);
    extension[COFFEE_PANIC_EXTENSION_TIMEOUT_SLOT_OFFSET] = candidate_slot;
    panic_memory_barrier();
    extension[COFFEE_PANIC_EXTENSION_MARKER_OFFSET] =
        COFFEE_PANIC_EXTENSION_MARKER;
    panic_memory_barrier();
}

bool coffee_panic_record_boot_timeout(uint32_t elapsed_ms,
                                      uint32_t deadline_ms) {
    volatile const coffee_panic_context_t *context = &coffee_panic_region.context;
    if (deadline_ms == 0U || !context_valid() ||
        (context->flags & COFFEE_PANIC_CONTEXT_FLAG_CANDIDATE) == 0U ||
        context->transaction_id[0] == '\0' || context->release_id[0] == '\0') {
        return false;
    }

    int free_slot = -1;
    int old_slot = -1;
    uint32_t oldest_context_generation = UINT32_MAX;
    bool matching_timeout = false;
    for (uint32_t index = 0; index < COFFEE_PANIC_RECORD_COUNT; ++index) {
        volatile coffee_panic_record_t *record = &coffee_panic_region.records[index];
        if (!record_valid(record)) {
            if (record->commit == COFFEE_PANIC_WRITING_MAGIC) continue;
            if (free_slot < 0) free_slot = (int)index;
            continue;
        }
        if (record_has_candidate_identity(record, context)) {
            if ((record->flags & COFFEE_PANIC_FLAG_BOOT_TIMEOUT) != 0U &&
                record->context_generation == context->generation &&
                timeout_extension_matches(record,
                    context_trial_poc_generation(context))) {
                matching_timeout = true;
            } else if ((record->flags & COFFEE_PANIC_FLAG_BOOT_TIMEOUT) != 0U &&
                       record->context_generation != context->generation) {
                if (old_slot < 0 ||
                    record->context_generation < oldest_context_generation) {
                    old_slot = (int)index;
                    oldest_context_generation = record->context_generation;
                }
            }
            // A non-timeout record with this candidate identity is a genuine
            // panic; never replace it with a boot-timeout report.
            continue;
        }
        if (old_slot < 0 || record->context_generation < oldest_context_generation) {
            old_slot = (int)index;
            oldest_context_generation = record->context_generation;
        }
    }
    if (matching_timeout) return true;
    const int selected = free_slot >= 0 ? free_slot : old_slot;
    if (selected < 0) return false;

    volatile coffee_panic_record_t *record =
        &coffee_panic_region.records[(size_t)selected];
    record->commit = COFFEE_PANIC_WRITING_MAGIC;
    panic_memory_barrier();
    record->magic = COFFEE_PANIC_RECORD_MAGIC;
    record->schema = COFFEE_PANIC_SCHEMA;
    record->size_bytes = COFFEE_PANIC_RECORD_BYTES;
    record->sequence = context->generation <= (UINT32_MAX - 2U) / 2U ?
        context->generation * 2U + (uint32_t)selected + 1U :
        (uint32_t)selected + 1U;
    record->checksum = 0U;
    record->flags = COFFEE_PANIC_FLAG_BOOT_TIMEOUT;
    record->core = UINT32_MAX;
    record->exception = COFFEE_PANIC_BOOT_TIMEOUT_EXCEPTION;
    record->pc = 0U;
    record->sp = 0U;
    record->a0 = 0U;
    record->ps = 0U;
    record->exccause = 0U;
    record->excvaddr = 0U;
    record->address = 0U;
    record->sar = 0U;
    record->context_generation = context->generation;
    copy_record_identity(record, context);
    extension_write_boot_timeout(record->reserved,
        context_trial_poc_generation(context), elapsed_ms, deadline_ms,
        context_trial_poc_slot(context));
    record->checksum = checksum_bytes((volatile const uint8_t *)record,
                                      sizeof(*record));
    panic_memory_barrier();
    record->commit = COFFEE_PANIC_COMMIT_MAGIC;
    panic_memory_barrier();
    return record_valid(record);
}

static void IRAM_ATTR panic_record_capture_internal(
    uint32_t core, uint32_t exception, uint32_t flags, uint32_t pc,
    uint32_t sp, uint32_t a0, uint32_t ps, uint32_t exccause,
    uint32_t excvaddr, uint32_t address, uint32_t sar,
    const void *a2_a15_bytes) {
    /* One fixed slot per ESP32-S3 core avoids an SMP panic-time lock. */
    if (core >= COFFEE_PANIC_RECORD_COUNT) return;
    volatile coffee_panic_record_t *slot = &coffee_panic_region.records[core];
    if (record_valid(slot) || slot->commit == COFFEE_PANIC_WRITING_MAGIC) return;

    bool has_context = context_valid();
    uint32_t context_generation =
        has_context ? coffee_panic_region.context.generation : 0U;
    uint32_t sequence = context_generation <= (UINT32_MAX - 2U) / 2U ?
        context_generation * 2U + core + 1U : core + 1U;
    if (sequence == 0U) sequence = core + 1U;

    slot->commit = COFFEE_PANIC_WRITING_MAGIC;
    panic_memory_barrier();
    slot->magic = COFFEE_PANIC_RECORD_MAGIC;
    slot->schema = COFFEE_PANIC_SCHEMA;
    slot->size_bytes = COFFEE_PANIC_RECORD_BYTES;
    slot->sequence = sequence;
    slot->checksum = 0U;
    slot->flags = flags;
    slot->core = core;
    slot->exception = exception;
    slot->pc = pc;
    slot->sp = sp;
    slot->a0 = a0;
    slot->ps = ps;
    slot->exccause = exccause;
    slot->excvaddr = excvaddr;
    slot->address = address;
    slot->context_generation = context_generation;
    if (has_context) {
        copy_record_identity(slot, &coffee_panic_region.context);
    } else {
        for (size_t index = 0; index < sizeof(slot->transaction_id); ++index) {
            slot->transaction_id[index] = 0U;
        }
        for (size_t index = 0; index < sizeof(slot->release_id); ++index) {
            slot->release_id[index] = 0U;
        }
        for (size_t index = 0; index < sizeof(slot->runtime_id); ++index) {
            slot->runtime_id[index] = 0U;
        }
        for (size_t index = 0; index < sizeof(slot->firmware_version); ++index) {
            slot->firmware_version[index] = 0U;
        }
    }
    slot->sar = sar;
    volatile uint8_t *extension = slot->reserved;
    const bool pending_extension = extension_pending(extension);
    if (!pending_extension) {
        if (a2_a15_bytes != NULL) {
            extension_begin_layout(extension,
                COFFEE_PANIC_EXTENSION_VERSION,
                COFFEE_PANIC_EXTENSION_V1_BYTES, 0U);
        } else {
            extension_clear(extension);
        }
    }
    extension_write_registers(extension, a2_a15_bytes);
    if (!pending_extension && a2_a15_bytes != NULL) {
        panic_memory_barrier();
        extension[COFFEE_PANIC_EXTENSION_MARKER_OFFSET] =
            COFFEE_PANIC_EXTENSION_MARKER;
    }
    slot->checksum = checksum_bytes((volatile const uint8_t *)slot,
                                    sizeof(*slot));
    panic_memory_barrier();
    slot->commit = COFFEE_PANIC_COMMIT_MAGIC;
    panic_memory_barrier();
}

void IRAM_ATTR coffee_panic_record_capture(uint32_t core, uint32_t exception,
                                           uint32_t flags, uint32_t pc,
                                           uint32_t sp, uint32_t a0,
                                           uint32_t ps, uint32_t exccause,
                                           uint32_t excvaddr, uint32_t address,
                                           uint32_t sar) {
    panic_record_capture_internal(core, exception, flags, pc, sp, a0, ps,
                                  exccause, excvaddr, address, sar, NULL);
}

void IRAM_ATTR coffee_panic_record_capture_with_registers(
    uint32_t core, uint32_t exception, uint32_t flags, uint32_t pc,
    uint32_t sp, uint32_t a0, uint32_t ps, uint32_t exccause,
    uint32_t excvaddr, uint32_t address, uint32_t sar,
    const void *a2_a15_bytes) {
    panic_record_capture_internal(core, exception, flags, pc, sp, a0, ps,
                                  exccause, excvaddr, address, sar,
                                  a2_a15_bytes);
}

void IRAM_ATTR coffee_panic_record_queue_copy_fault(
    uint32_t core, uint32_t queue_handle, uint32_t item_size,
    uint32_t pc_head, uint32_t pc_write_to, uint32_t item_source,
    uint32_t task_handle, uint32_t caller_pc, uint32_t queue_type,
    uint32_t queue_length, uint32_t messages_waiting,
    uint32_t copy_position, uint32_t pc_read_from) {
    if (core >= COFFEE_PANIC_RECORD_COUNT || item_size == 0U ||
        item_source != 0U) return;

    volatile coffee_panic_record_t *slot = &coffee_panic_region.records[core];
    if (record_valid(slot) || slot->commit == COFFEE_PANIC_WRITING_MAGIC) {
        return;
    }

    volatile uint8_t *extension = slot->reserved;
    extension_begin_layout(extension, COFFEE_PANIC_EXTENSION_VERSION,
        COFFEE_PANIC_EXTENSION_V1_BYTES,
        COFFEE_PANIC_EXTENSION_FLAG_QUEUE_COPY_FAULT);
    extension_write_u32(extension, COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
                            COFFEE_PANIC_EXTENSION_QUEUE_HANDLE_OFFSET,
                        queue_handle);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_ITEM_SIZE_OFFSET, item_size);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_HEAD_OFFSET, pc_head);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_WRITE_TO_OFFSET, pc_write_to);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_ITEM_SOURCE_OFFSET, item_source);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_TASK_OFFSET, task_handle);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_CALLER_PC_OFFSET, caller_pc);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_TYPE_OFFSET, queue_type);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_LENGTH_OFFSET, queue_length);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_WAITING_OFFSET, messages_waiting);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_COPY_POSITION_OFFSET,
        copy_position);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_QUEUE_OFFSET +
            COFFEE_PANIC_EXTENSION_QUEUE_READ_FROM_OFFSET, pc_read_from);
    panic_memory_barrier();
    extension[COFFEE_PANIC_EXTENSION_MARKER_OFFSET] =
        COFFEE_PANIC_EXTENSION_MARKER;
    panic_memory_barrier();
}

void IRAM_ATTR coffee_panic_record_callers(uint32_t core, uint32_t fault_pc,
                                          const uint32_t *pcs, size_t count) {
    if (core >= COFFEE_PANIC_RECORD_COUNT || pcs == NULL || count == 0U)
        return;
    volatile coffee_panic_record_t *slot = &coffee_panic_region.records[core];
    if (!record_valid(slot) || slot->pc != fault_pc || slot->flags != 0U)
        return;
    volatile uint8_t *extension = slot->reserved;
    /* Preserve richer abort/queue diagnostics, and the first captured trace. */
    const uint32_t flags = extension_read_u32(extension,
        COFFEE_PANIC_EXTENSION_FLAGS_OFFSET);
    if (flags & ~COFFEE_PANIC_EXTENSION_FLAG_REGISTERS) return;
    if (count > COFFEE_PANIC_EXTENSION_CALLERS_CAPACITY)
        count = COFFEE_PANIC_EXTENSION_CALLERS_CAPACITY;
    const int64_t uptime_us = esp_timer_get_time();
    slot->commit = COFFEE_PANIC_WRITING_MAGIC;
    panic_memory_barrier();
    extension_write_u32(extension, COFFEE_PANIC_EXTENSION_MAGIC_OFFSET,
                        COFFEE_PANIC_EXTENSION_MAGIC);
    extension_write_u16(extension, COFFEE_PANIC_EXTENSION_VERSION_OFFSET,
                        COFFEE_PANIC_EXTENSION_CALLERS_VERSION);
    extension_write_u16(extension, COFFEE_PANIC_EXTENSION_LENGTH_OFFSET,
                        COFFEE_PANIC_EXTENSION_CALLERS_BYTES);
    extension_write_u32(extension, COFFEE_PANIC_EXTENSION_FLAGS_OFFSET,
                        flags | COFFEE_PANIC_EXTENSION_FLAG_CALLERS);
    for (size_t i = 0; i < COFFEE_PANIC_EXTENSION_CALLERS_CAPACITY; ++i)
        extension_write_u32(extension,
            COFFEE_PANIC_EXTENSION_CALLERS_OFFSET + i * sizeof(uint32_t),
            i < count ? pcs[i] : 0U);
    extension_write_u32(extension, COFFEE_PANIC_EXTENSION_CALLERS_COUNT_OFFSET,
                        (uint32_t)count);
    extension_write_u32(extension, COFFEE_PANIC_EXTENSION_CALLERS_UPTIME_OFFSET,
                        (uint32_t)uptime_us);
    extension_write_u32(extension,
        COFFEE_PANIC_EXTENSION_CALLERS_UPTIME_OFFSET + 4U,
        (uint32_t)((uint64_t)uptime_us >> 32));
    extension[COFFEE_PANIC_EXTENSION_MARKER_OFFSET] =
        COFFEE_PANIC_EXTENSION_MARKER;
    slot->checksum = checksum_bytes((volatile const uint8_t *)slot,
                                    sizeof(*slot));
    panic_memory_barrier();
    slot->commit = COFFEE_PANIC_COMMIT_MAGIC;
    panic_memory_barrier();
}

const uint8_t *coffee_panic_record_snapshot(size_t *size_bytes) {
    if (size_bytes != NULL) *size_bytes = sizeof(coffee_panic_region);
    return (const uint8_t *)(const void *)&coffee_panic_region;
}
