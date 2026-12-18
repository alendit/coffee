"""Checks retained panic-record ABI, writer behavior, linker patch, and reader."""

import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from tools import panic_record
from tools.rust_host import rust_link_args
from tools.native_source import read_native_source


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"
PATCH = NATIVE / "coffee-panic-rtc.patch"
REGISTER_PATCH = NATIVE / "coffee-panic-register-extension.patch"
QUEUE_DIAGNOSTIC_PATCH = NATIVE / "coffee-queue-copy-diagnostic.patch"
ABORT_CONTEXT_PATCH = NATIVE / "coffee-panic-abort-context.patch"
CALLERS_PATCH = NATIVE / "coffee-panic-callers.patch"
DEFAULT_IDF = Path(
    "/private/tmp/coffee-bookoo-native-build-20261021/esp-idf")


_C_HARNESS = r'''
#include "coffee_panic_record.h"
#include <stdio.h>
#include <string.h>

static int64_t s_fake_timer_us;

int64_t esp_timer_get_time(void) {
    return s_fake_timer_us;
}

static int write_region(const char *prefix, const char *suffix) {
    char path[512];
    if (snprintf(path, sizeof(path), "%s-%s.bin", prefix, suffix) >=
        (int)sizeof(path)) return 1;
    FILE *file = fopen(path, "wb");
    if (file == NULL) return 2;
    size_t size = 0;
    const uint8_t *raw = coffee_panic_record_snapshot(&size);
    int ok = size == COFFEE_PANIC_RTC_BYTES &&
             fwrite(raw, 1, size, file) == size;
    fclose(file);
    return ok ? 0 : 3;
}

static int write_abort_snapshot(const char *prefix, const char *suffix,
                                const char *release, const char *runtime,
                                uint64_t uptime_us, uint32_t caller_pc,
                                const char *message, uint32_t origin,
                                const uint32_t registers[14]) {
    volatile uint8_t *region = (volatile uint8_t *)&coffee_panic_region;
    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0U;
    }
    if (!coffee_panic_record_set_running(release, runtime,
                                         "20261104120000")) return 1;
    s_fake_timer_us = (int64_t)uptime_us;
    coffee_panic_record_abort_context(0U, caller_pc, message, origin);
    if (coffee_panic_region.records[0].commit != 0U ||
        coffee_panic_region.records[0].reserved[0] !=
            COFFEE_PANIC_EXTENSION_MARKER) return 2;
    coffee_panic_record_capture_with_registers(0U, 4U,
        COFFEE_PANIC_FLAG_ABORT, 0x40005678U, 0x3fc10000U,
        0x40005555U, 0x00060025U, 3U, 0x3fca0000U, 0x40005678U,
        8U, registers);
    if (coffee_panic_region.records[0].commit != COFFEE_PANIC_COMMIT_MAGIC) {
        return 3;
    }
    return write_region(prefix, suffix);
}

static int write_abort_precedence_snapshot(const char *prefix,
                                           const char *release,
                                           const uint32_t registers[14]) {
    volatile uint8_t *region = (volatile uint8_t *)&coffee_panic_region;
    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0U;
    }
    if (!coffee_panic_record_set_running(release, "boot-abort",
                                         "20261104120000")) return 1;
    const char *message =
        "abort() was called at PC 0x40345678 on core 0";
    s_fake_timer_us = 1234;
    coffee_panic_record_abort_context(0U, 0x40345678U, message,
        COFFEE_PANIC_ABORT_ORIGIN_LIBC);
    uint8_t first_extension[sizeof(coffee_panic_region.records[0].reserved)];
    memcpy(first_extension,
           (const void *)coffee_panic_region.records[0].reserved,
           sizeof(first_extension));
    s_fake_timer_us = 9999;
    coffee_panic_record_abort_context(0U, 0x40356789U, message,
        COFFEE_PANIC_ABORT_ORIGIN_ESP_SYSTEM);
    if (memcmp(first_extension,
               (const void *)coffee_panic_region.records[0].reserved,
               sizeof(first_extension)) != 0) return 2;
    coffee_panic_record_capture_with_registers(0U, 4U,
        COFFEE_PANIC_FLAG_ABORT, 0x40005678U, 0x3fc10000U,
        0x40005555U, 0x00060025U, 3U, 0x3fca0000U, 0x40005678U,
        8U, registers);
    if (coffee_panic_region.records[0].commit != COFFEE_PANIC_COMMIT_MAGIC) {
        return 3;
    }
    return write_region(prefix, "abort-precedence");
}

int main(int argc, char **argv) {
    if (argc != 2) return 10;
    volatile uint8_t *region = (volatile uint8_t *)&coffee_panic_region;
    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0;
    }
    char transaction[65], release[65];
    memset(transaction, 'a', 64); transaction[64] = 0;
    memset(release, 'b', 64); release[64] = 0;
    if (!coffee_panic_record_set_candidate(transaction, release)) return 11;
    if (!coffee_panic_record_set_running(release, "boot-123", "20261018120000")) {
        return 12;
    }
    coffee_panic_region.records[0].commit = COFFEE_PANIC_WRITING_MAGIC;
    coffee_panic_record_capture(0, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40000001, 0x3fc10000, 0x40005555, 0x00060025,
        3, 0x3fca0000, 0x40000001, 7);
    if (coffee_panic_region.records[0].commit != COFFEE_PANIC_WRITING_MAGIC) {
        return 13;
    }
    coffee_panic_record_prepare_boot();
    if (coffee_panic_region.records[0].commit != 0U) return 14;
    coffee_panic_record_capture(0, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40012345, 0x3fc10000, 0x40005555, 0x00060025,
        3, 0x3fca0000, 0x40012345, 8);
    if (coffee_panic_region.records[0].commit != COFFEE_PANIC_COMMIT_MAGIC ||
        coffee_panic_region.records[1].commit == COFFEE_PANIC_COMMIT_MAGIC) {
        return 15;
    }
    coffee_panic_record_t first;
    memcpy(&first, (const void *)&coffee_panic_region.records[0], sizeof(first));
    /* Model an ordinary app/recovery reset: the NOLOAD RTC region is retained. */
    if (!coffee_panic_record_set_running(release, "boot-recovered",
                                         "20261018120001")) return 14;
    coffee_panic_record_capture(1, 2, 0, 0x40022222, 0x3fc20000,
        0x40006666, 0x00060025, 0, 0, 0x40022222, 9);
    if (memcmp(&first, (const void *)&coffee_panic_region.records[0],
               sizeof(first)) != 0 ||
        coffee_panic_region.records[1].commit != COFFEE_PANIC_COMMIT_MAGIC) {
        return 16;
    }
    uint8_t full_region[COFFEE_PANIC_RTC_BYTES];
    memcpy(full_region, (const void *)&coffee_panic_region, sizeof(full_region));
    coffee_panic_record_capture(1, 2, 0, 0x40029999, 0x3fc20000,
        0x40006666, 0x00060025, 0, 0, 0x40029999, 9);
    if (memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 17;
    if (write_region(argv[1], "valid") != 0) return 18;

    coffee_panic_region.records[1].checksum ^= 1U;
    coffee_panic_record_capture(1, 3, 0, 0x40033333, 0x3fc30000,
        0x40007777, 0x00060025, 1, 0x3fcb0000, 0x40033333, 10);
    if (memcmp(&first, (const void *)&coffee_panic_region.records[0],
               sizeof(first)) != 0) return 19;
    if (write_region(argv[1], "repaired") != 0) return 20;

    coffee_panic_region.records[0].commit = 0;
    coffee_panic_region.records[1].commit = 0;
    coffee_panic_record_capture(0, 1, 0, 0x40044444, 0x3fc40000,
        0x40008888, 0x00060025, 2, 0x3fcc0000, 0x40044444, 11);
    if (coffee_panic_region.records[0].commit != COFFEE_PANIC_COMMIT_MAGIC) {
        return 21;
    }
    if (write_region(argv[1], "torn") != 0) return 22;

    coffee_panic_region.context.checksum ^= 1U;
    coffee_panic_region.records[0].commit = 0;
    coffee_panic_region.records[1].commit = 0;
    coffee_panic_record_capture(0, 4, 0, 0x40055555, 0x3fc50000,
        0x40009999, 0x00060025, 3, 0x3fcd0000, 0x40055555, 12);
    if (write_region(argv[1], "bad-context") != 0) return 23;

    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0U;
    }
    if (!coffee_panic_record_set_running(release, "boot-queue",
                                         "20261018120002")) return 24;
    coffee_panic_record_queue_copy_fault(0, 0x3fcda000, 0,
        0x3fcec100, 0x3fcec130, 0, 0x3fcdeb10, 0x40388c59,
        2, 8, 3, 0, 0x3fcec0e8);
    if (coffee_panic_region.records[0].reserved[0] != 0U) return 25;
    coffee_panic_record_queue_copy_fault(0, 0x3fcda000, 24,
        0x3fcec100, 0x3fcec130, 0x3fcdf000, 0x3fcdeb10, 0x40388c59,
        2, 8, 3, 0, 0x3fcec0e8);
    if (coffee_panic_region.records[0].reserved[0] != 0U) return 26;
    coffee_panic_record_queue_copy_fault(0, 0x3fcda000, 24,
        0x3fcec100, 0x3fcec130, 0, 0x3fcdeb10, 0x40388c59,
        2, 8, 3, 0, 0x3fcec0e8);
    if (coffee_panic_region.records[0].reserved[0] !=
        COFFEE_PANIC_EXTENSION_MARKER) return 27;
    uint8_t pending_queue_extension[sizeof(coffee_panic_region.records[0].reserved)];
    memcpy(pending_queue_extension,
           (const void *)coffee_panic_region.records[0].reserved,
           sizeof(pending_queue_extension));
    coffee_panic_record_abort_context(0U, 0x40345678U,
        "abort() must not replace pending queue evidence",
        COFFEE_PANIC_ABORT_ORIGIN_LIBC);
    if (memcmp(pending_queue_extension,
               (const void *)coffee_panic_region.records[0].reserved,
               sizeof(pending_queue_extension)) != 0) return 28;
    uint32_t registers[14];
    for (size_t index = 0; index < 14U; ++index) {
        registers[index] = 0xa2000000U + (uint32_t)index;
    }
    coffee_panic_record_capture_with_registers(0, 4,
        COFFEE_PANIC_FLAG_ABORT, 0x40056f5c, 0x3fcdca30,
        0x40388c59, 0x00060025, 28, 0, 0x40056f5c, 7, registers);
    if (coffee_panic_region.records[0].commit != COFFEE_PANIC_COMMIT_MAGIC) {
        return 29;
    }
    if (write_region(argv[1], "queue-copy-fault") != 0) return 30;
    memcpy(full_region, (const void *)&coffee_panic_region, sizeof(full_region));
    coffee_panic_record_abort_context(0U, 0x40345678U,
        "abort() must not replace a committed record",
        COFFEE_PANIC_ABORT_ORIGIN_LIBC);
    if (memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 31;
    coffee_panic_record_queue_copy_fault(0, 0x3fcda100, 16,
        0x3fcec200, 0x3fcec230, 0, 0x3fcdeb20, 0x40381234,
        3, 4, 1, 1, 0x3fcec1e8);
    coffee_panic_record_capture_with_registers(0, 4,
        COFFEE_PANIC_FLAG_ABORT, 0x40056f5c, 0x3fcdca30,
        0x40388c59, 0x00060025, 28, 0, 0x40056f5c, 8, registers);
    if (memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 32;

    const char short_message[] =
        "abort() was called at PC 0x40345678 on core 0";
    char long_message[80];
    memset(long_message, 'L', sizeof(long_message) - 1U);
    long_message[sizeof(long_message) - 1U] = '\0';
    if (write_abort_snapshot(argv[1], "abort-short", release, "boot-abort",
            1234567890123ULL, 0x40345678U, short_message,
            COFFEE_PANIC_ABORT_ORIGIN_ESP_SYSTEM, registers) != 0) {
        return 33;
    }
    if (write_abort_snapshot(argv[1], "abort-long", release, "boot-abort",
            2234567890123ULL, 0x40356789U, long_message,
            COFFEE_PANIC_ABORT_ORIGIN_ESP_SYSTEM, registers) != 0) {
        return 34;
    }
    if (write_abort_snapshot(argv[1], "abort-null", release, "boot-abort",
            3234567890123ULL, 0x4036789aU, NULL,
            COFFEE_PANIC_ABORT_ORIGIN_ESP_SYSTEM, registers) != 0) {
        return 35;
    }
    if (write_abort_precedence_snapshot(argv[1], release, registers) != 0) {
        return 46;
    }

    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0U;
    }
    char candidate_transaction[65], candidate_release[65];
    memset(candidate_transaction, 'd', 64); candidate_transaction[64] = 0;
    memset(candidate_release, 'e', 64); candidate_release[64] = 0;
    if (!coffee_panic_record_set_candidate_trial(
            candidate_transaction, candidate_release, 117U, 1U)) return 31;
    char snapshot_transaction[65] = {};
    uint32_t snapshot_generation = 0U;
    uint8_t snapshot_slot = UINT8_MAX;
    if (!coffee_panic_record_candidate_snapshot(candidate_release,
            snapshot_transaction, sizeof(snapshot_transaction),
            &snapshot_generation, &snapshot_slot) ||
        strcmp(snapshot_transaction, candidate_transaction) != 0 ||
        snapshot_generation != 117U || snapshot_slot != 1U) return 32;
    coffee_panic_record_capture(0, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40012345, 0x3fc10000, 0x40005555, 0x00060025,
        3, 0x3fca0000, 0x40012345, 8);
    coffee_panic_record_t current_trial_panic;
    memcpy(&current_trial_panic,
           (const void *)&coffee_panic_region.records[0],
           sizeof(current_trial_panic));
    if (!coffee_panic_record_boot_timeout(150120U, 150000U) ||
        memcmp(&current_trial_panic,
               (const void *)&coffee_panic_region.records[0],
               sizeof(current_trial_panic)) != 0 ||
        (coffee_panic_region.records[1].flags &
         COFFEE_PANIC_FLAG_BOOT_TIMEOUT) == 0U) return 33;
    coffee_panic_record_t timeout_record;
    memcpy(&timeout_record, (const void *)&coffee_panic_region.records[1],
           sizeof(timeout_record));
    coffee_panic_record_capture(1, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40022222, 0x3fc20000, 0x40006666, 0x00060025,
        3, 0x3fcb0000, 0x40022222, 9);
    if (memcmp(&timeout_record,
               (const void *)&coffee_panic_region.records[1],
               sizeof(timeout_record)) != 0) return 34;
    if (write_region(argv[1], "timeout") != 0) return 35;
    coffee_panic_record_prepare_boot();
    if (!coffee_panic_record_set_running(release, "fallback-old",
                                         "20261018120003")) return 36;
    if (memcmp(&timeout_record,
               (const void *)&coffee_panic_region.records[1],
               sizeof(timeout_record)) != 0 ||
        coffee_panic_record_candidate_snapshot(candidate_release, NULL, 0,
            &snapshot_generation, &snapshot_slot)) return 37;
    if (write_region(argv[1], "timeout-after-fallback") != 0) return 38;

    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0U;
    }
    if (!coffee_panic_record_set_running(release, "old-context",
                                         "20261018120004")) return 39;
    coffee_panic_record_capture(0, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40033333, 0x3fc30000, 0x40007777, 0x00060025,
        3, 0x3fcc0000, 0x40033333, 10);
    coffee_panic_record_capture(1, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40044444, 0x3fc40000, 0x40008888, 0x00060025,
        3, 0x3fcd0000, 0x40044444, 11);
    coffee_panic_record_t old_record;
    memcpy(&old_record, (const void *)&coffee_panic_region.records[1],
           sizeof(old_record));
    if (!coffee_panic_record_set_candidate_trial(
            candidate_transaction, candidate_release, 118U, 0U) ||
        !coffee_panic_record_boot_timeout(150100U, 150000U) ||
        (coffee_panic_region.records[0].flags &
         COFFEE_PANIC_FLAG_BOOT_TIMEOUT) == 0U ||
        memcmp(&old_record, (const void *)&coffee_panic_region.records[1],
               sizeof(old_record)) != 0) return 40;
    if (write_region(argv[1], "timeout-replaced-old") != 0) return 41;

    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0U;
    }
    if (!coffee_panic_record_set_candidate_trial(
            candidate_transaction, candidate_release, 119U, 1U)) return 42;
    coffee_panic_record_capture(0, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40055555, 0x3fc50000, 0x40009999, 0x00060025,
        3, 0x3fce0000, 0x40055555, 12);
    coffee_panic_record_capture(1, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40066666, 0x3fc60000, 0x4000aaaa, 0x00060025,
        3, 0x3fcf0000, 0x40066666, 13);
    memcpy(full_region, (const void *)&coffee_panic_region, sizeof(full_region));
    if (coffee_panic_record_boot_timeout(150000U, 150000U) ||
        memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 43;

    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index) {
        region[index] = 0U;
    }
    if (!coffee_panic_record_set_candidate_trial(
            candidate_transaction, candidate_release, 120U, 0U)) return 44;
    coffee_panic_record_capture(1, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40077777, 0x3fc70000, 0x4000bbbb, 0x00060025,
        3, 0x3fd00000, 0x40077777, 14);
    coffee_panic_region.records[0].commit = COFFEE_PANIC_WRITING_MAGIC;
    memcpy(full_region, (const void *)&coffee_panic_region, sizeof(full_region));
    if (coffee_panic_record_boot_timeout(150120U, 150000U) ||
        memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 45;
    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index)
        region[index] = 0U;
    if (!coffee_panic_record_set_running(release, "callers",
                                         "20261106090000")) return 46;
    coffee_panic_record_capture_with_registers(0, 4, 0, 0x4038bf31,
        0x3fccd860, 0x80389737, 0x60033, 28, 40, 0x4038bf31, 2,
        registers);
    memcpy(full_region, (const void *)&coffee_panic_region, sizeof(full_region));
    uint32_t callers[20];
    for (size_t i = 0; i < 20; ++i) callers[i] = 0x40380000U + (uint32_t)i;
    coffee_panic_record_callers(0, 0xdeadbeef, callers, 20);
    if (memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 47;
    s_fake_timer_us = 1234567890123LL;
    coffee_panic_record_callers(0, 0x4038bf31, callers, 20);
    if (write_region(argv[1], "callers") != 0) return 48;
    memcpy(full_region, (const void *)&coffee_panic_region, sizeof(full_region));
    coffee_panic_record_callers(0, 0x4038bf31, callers + 1, 1);
    if (memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 49;
    coffee_panic_record_abort_context(1, 0x40345678, "abort message", 0);
    coffee_panic_record_capture_with_registers(1, 4, COFFEE_PANIC_FLAG_ABORT,
        0x40345678, 0x3fccd860, 0x80389737, 0x60033, 28, 40, 0x40345678,
        2, registers);
    memcpy(full_region, (const void *)&coffee_panic_region, sizeof(full_region));
    coffee_panic_record_callers(1, 0x40345678, callers, 20);
    if (memcmp(full_region, (const void *)&coffee_panic_region,
               sizeof(full_region)) != 0) return 50;
    return 0;
}
'''


_LIBC_ABORT_HANDOFF_HARNESS = r'''
#include "coffee_panic_record.h"
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void abort(void);

static jmp_buf s_handoff;
static int64_t s_clock_us;
static int s_staged_before_handoff;
static const char *s_prefix;

int64_t esp_timer_get_time(void) { return s_clock_us; }
uint32_t esp_cpu_get_core_id(void) { return 0U; }

char *itoa(int value, char *output, int base) {
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    char reverse[16];
    uint32_t number = (uint32_t)value;
    size_t length = 0U;
    if (base < 2 || base > 36) return output;
    do {
        reverse[length++] = digits[number % (uint32_t)base];
        number /= (uint32_t)base;
    } while (number != 0U);
    for (size_t index = 0; index < length; ++index)
        output[index] = reverse[length - index - 1U];
    output[length] = '\0';
    return output;
}

static uint16_t read_u16(volatile const uint8_t *bytes, size_t offset) {
    return (uint16_t)bytes[offset] |
           (uint16_t)((uint16_t)bytes[offset + 1U] << 8);
}

static uint32_t read_u32(volatile const uint8_t *bytes, size_t offset) {
    return (uint32_t)bytes[offset] |
           ((uint32_t)bytes[offset + 1U] << 8) |
           ((uint32_t)bytes[offset + 2U] << 16) |
           ((uint32_t)bytes[offset + 3U] << 24);
}

static uint64_t read_u64(volatile const uint8_t *bytes, size_t offset) {
    return (uint64_t)read_u32(bytes, offset) |
           ((uint64_t)read_u32(bytes, offset + 4U) << 32);
}

static int message_matches(volatile const uint8_t *bytes,
                           const char *message) {
    int ended = message == NULL;
    for (size_t index = 0;
         index < COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_BYTES; ++index) {
        uint8_t expected = 0U;
        if (!ended && index <
                COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_BYTES - 1U) {
            expected = (uint8_t)message[index];
            if (expected == 0U) ended = 1;
        }
        if (bytes[COFFEE_PANIC_EXTENSION_ABORT_MESSAGE_OFFSET + index] !=
            expected) return 0;
    }
    return 1;
}

static int write_snapshot(void) {
    char path[512];
    if (snprintf(path, sizeof(path), "%s-libc-abort.bin", s_prefix) >=
        (int)sizeof(path)) return 1;
    FILE *file = fopen(path, "wb");
    if (file == NULL) return 2;
    size_t size = 0U;
    const uint8_t *raw = coffee_panic_record_snapshot(&size);
    int ok = size == COFFEE_PANIC_RTC_BYTES &&
             fwrite(raw, 1, size, file) == size;
    fclose(file);
    return ok ? 0 : 3;
}

void esp_system_abort(const char *details) {
    volatile coffee_panic_record_t *record = &coffee_panic_region.records[0];
    volatile const uint8_t *extension = record->reserved;
    const uint32_t flags = read_u32(extension,
        COFFEE_PANIC_EXTENSION_FLAGS_OFFSET);
    s_staged_before_handoff = record->commit == 0U &&
        extension[COFFEE_PANIC_EXTENSION_MARKER_OFFSET] ==
            COFFEE_PANIC_EXTENSION_MARKER &&
        read_u16(extension, COFFEE_PANIC_EXTENSION_VERSION_OFFSET) ==
            COFFEE_PANIC_EXTENSION_ABORT_VERSION &&
        (flags & COFFEE_PANIC_EXTENSION_FLAG_ABORT_LIBC_ORIGIN) != 0U &&
        read_u64(extension, COFFEE_PANIC_EXTENSION_ABORT_UPTIME_OFFSET) ==
            (uint64_t)s_clock_us &&
        read_u32(extension, COFFEE_PANIC_EXTENSION_ABORT_CALLER_PC_OFFSET) !=
            0U &&
        message_matches(extension, details);
    coffee_panic_record_capture(0U, 4U, COFFEE_PANIC_FLAG_ABORT,
        0x40005678U, 0x3fc10000U, 0x40005555U, 0x00060025U,
        3U, 0x3fca0000U, 0x40005678U, 8U);
    if (write_snapshot() != 0) s_staged_before_handoff = 0;
    longjmp(s_handoff, 1);
}

int main(int argc, char **argv) {
    if (argc != 2) return 10;
    s_prefix = argv[1];
    volatile uint8_t *region = (volatile uint8_t *)&coffee_panic_region;
    for (size_t index = 0; index < COFFEE_PANIC_RTC_BYTES; ++index)
        region[index] = 0U;
    char release[65];
    memset(release, 'b', 64U);
    release[64] = '\0';
    if (!coffee_panic_record_set_running(release, "runtime-a",
                                         "20261104120000")) return 11;
    s_clock_us = 765432109876LL;
    if (setjmp(s_handoff) == 0) {
        abort();
        return 12;
    }
    return s_staged_before_handoff ? 0 : 13;
}
'''


class PanicRecordTests(unittest.TestCase):
    def test_ota_diagnostic_imports_work_without_repository_on_python_path(self):
        environment = dict(os.environ)
        environment.pop("PYTHONPATH", None)
        result = subprocess.run([
            sys.executable, "-c",
            "import workspace_client, startup_diagnostics, panic_record; "
            "assert panic_record.REGION_BYTES == 1024"],
            cwd=ROOT / "tools", env=environment,
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    @classmethod
    def setUpClass(cls):
        cls.compiler = shutil.which("cc") or shutil.which("gcc") or \
            shutil.which("clang")

    def test_native_writer_preserves_first_and_recovers_torn_or_corrupt_slots(self):
        if self.compiler is None:
            self.skipTest("a C compiler is required for the native writer witness")
        with tempfile.TemporaryDirectory(prefix="coffee-panic-record-") as temp:
            temp_path = Path(temp)
            (temp_path / "esp_attr.h").write_text(
                "#define IRAM_ATTR\n", encoding="ascii")
            (temp_path / "esp_timer.h").write_text(
                "#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
                encoding="ascii")
            harness = temp_path / "panic_record_harness.c"
            harness.write_text(_C_HARNESS, encoding="ascii")
            executable = temp_path / "panic_record_harness"
            try:
                subprocess.run([
                    self.compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-DCOFFEE_PANIC_RECORD_HOST_TEST",
                    "-I", str(temp_path), "-I", str(NATIVE),
                    str(NATIVE / "coffee_panic_record.c"), str(harness),
                    "-o", str(executable),
                ], check=True, capture_output=True, text=True)
            except subprocess.CalledProcessError as exc:
                self.fail(exc.stderr)
            prefix = temp_path / "snapshot"
            subprocess.run([str(executable), str(prefix)], check=True,
                           capture_output=True, text=True)

            valid = panic_record.decode_region(
                Path(str(prefix) + "-valid.bin").read_bytes())
            self.assertTrue(valid["context"]["valid"])
            self.assertEqual(valid["context"]["transaction_id"], "a" * 64)
            self.assertEqual(valid["context"]["release_id"], "b" * 64)
            self.assertEqual(valid["context"]["runtime_id"], "boot-recovered")
            self.assertEqual(valid["context"]["firmware_version"],
                             "20261018120001")
            self.assertEqual([record["sequence"] for record in valid["records"]],
                             [5, 8])
            first, second = valid["records"]
            self.assertTrue(first["abort"])
            self.assertEqual((first["pc"], first["sp"], first["a0"],
                              first["exccause"], first["excvaddr"]),
                             (0x40012345, 0x3FC10000, 0x40005555,
                              3, 0x3FCA0000))
            self.assertEqual(first["runtime_id"], "boot-123")
            self.assertEqual(second["pc"], 0x40022222)
            self.assertEqual(second["transaction_id"], "a" * 64)
            self.assertEqual(second["runtime_id"], "boot-recovered")

            repaired = panic_record.decode_region(
                Path(str(prefix) + "-repaired.bin").read_bytes())
            self.assertEqual([record["sequence"] for record in repaired["records"]],
                             [5, 8])
            self.assertEqual(repaired["records"][0]["pc"], first["pc"])
            self.assertEqual(repaired["records"][1]["pc"], 0x40033333)

            torn = panic_record.decode_region(
                Path(str(prefix) + "-torn.bin").read_bytes())
            self.assertEqual(len(torn["records"]), 1)
            self.assertEqual(torn["records"][0]["pc"], 0x40044444)
            self.assertEqual(torn["record_slots"][1]["reason"], "uncommitted")

            bad_context = panic_record.decode_region(
                Path(str(prefix) + "-bad-context.bin").read_bytes())
            self.assertEqual(bad_context["context"]["reason"],
                             "checksum_mismatch")
            self.assertEqual(bad_context["records"][0]["transaction_id"], "")
            self.assertEqual(bad_context["records"][0]["release_id"], "")

            diagnostic = panic_record.decode_region(
                Path(str(prefix) + "-queue-copy-fault.bin").read_bytes())
            record = diagnostic["records"][0]
            extension = record["extension"]
            self.assertTrue(extension["valid"])
            self.assertEqual(extension["registers"], {
                "a%d" % (index + 2): 0xA2000000 + index
                for index in range(14)
            })
            self.assertEqual(extension["queue_copy_fault"], {
                "handle": 0x3FCDA000, "item_size": 24,
                "pc_head": 0x3FCEC100, "pc_write_to": 0x3FCEC130,
                "item_source": 0, "task_handle": 0x3FCDEB10,
                "caller_pc": 0x40388C59, "queue_type": 2,
                "length": 8, "messages_waiting": 3,
                "copy_position": 0, "pc_read_from": 0x3FCEC0E8,
            })
            self.assertEqual(first["extension"]["reason"], "absent")
            self.assertNotIn("abort_context", extension)

            callers = panic_record.decode_region(
                Path(str(prefix) + "-callers.bin").read_bytes())["records"][0]
            self.assertEqual(callers["pc"], 0x4038BF31)
            self.assertTrue(callers["extension"]["valid"])
            self.assertEqual(callers["extension"]["callers"],
                             [0x40380000 + i for i in range(12)])
            self.assertEqual(callers["extension"]["uptime_us"], 1234567890123)
            self.assertEqual(callers["extension"]["registers"],
                             extension["registers"])

            abort_cases = (
                ("short", 1234567890123, 0x40345678,
                 "abort() was called at PC 0x40345678 on core 0", False,
                 "esp_system_abort_caller"),
                ("long", 2234567890123, 0x40356789, "L" * 47, True,
                 "esp_system_abort_caller"),
                ("null", 3234567890123, 0x4036789A, "", False,
                 "esp_system_abort_caller"),
                ("precedence", 1234, 0x40345678,
                 "abort() was called at PC 0x40345678 on core 0", False,
                 "libc_abort_callsite"),
            )
            for (suffix, uptime_us, caller_pc, message, truncated,
                 origin) in abort_cases:
                decoded_abort = panic_record.decode_region(
                    Path(str(prefix) + "-abort-" + suffix + ".bin").read_bytes())
                self.assertEqual(len(decoded_abort["records"]), 1)
                abort_record = decoded_abort["records"][0]
                self.assertTrue(abort_record["abort"])
                self.assertEqual(abort_record["pc"], 0x40005678,
                                 "panic-frame PC remains distinct from libc caller")
                abort_extension = abort_record["extension"]
                self.assertTrue(abort_extension["valid"])
                self.assertEqual(abort_extension["version"],
                                 panic_record.EXTENSION_ABORT_VERSION)
                self.assertEqual(abort_extension["registers"]["a2"],
                                 0xA2000000)
                self.assertEqual(abort_extension["abort_context"], {
                    "origin": origin,
                    "uptime_us": uptime_us,
                    "caller_pc": caller_pc,
                    "message": message,
                    "message_truncated": truncated,
                })

            timeout = panic_record.decode_region(
                Path(str(prefix) + "-timeout.bin").read_bytes())
            panic_slot, timeout_slot = timeout["record_slots"]
            self.assertTrue(panic_slot["valid"])
            self.assertFalse(panic_slot["boot_timeout"])
            self.assertEqual(panic_slot["pc"], 0x40012345)
            self.assertTrue(timeout_slot["valid"])
            self.assertTrue(timeout_slot["boot_timeout"])
            self.assertEqual(timeout_slot["transaction_id"], "d" * 64)
            self.assertEqual(timeout_slot["release_id"], "e" * 64)
            self.assertEqual(timeout_slot["exception"],
                             panic_record.BOOT_TIMEOUT_EXCEPTION)
            self.assertEqual(timeout_slot["extension"]["boot_timeout"], {
                "poc_trial_generation": 117,
                "elapsed_ms": 150120,
                "deadline_ms": 150000,
                "candidate_slot": 1,
            })
            corrupt_timeout = bytearray(
                Path(str(prefix) + "-timeout.bin").read_bytes())
            timeout_start = (panic_record.CONTEXT_BYTES +
                             panic_record.RECORD_BYTES)
            struct.pack_into("<H", corrupt_timeout,
                             timeout_start + 255 + 5, 99)
            timeout_bytes = bytearray(
                corrupt_timeout[timeout_start:
                                timeout_start + panic_record.RECORD_BYTES])
            struct.pack_into("<I", timeout_bytes, 12,
                             panic_record._checksum(timeout_bytes))
            corrupt_timeout[timeout_start:
                            timeout_start + panic_record.RECORD_BYTES] = timeout_bytes
            corrupt_timeout_record = panic_record.decode_region(
                corrupt_timeout)["record_slots"][1]
            self.assertTrue(corrupt_timeout_record["valid"])
            self.assertTrue(corrupt_timeout_record["boot_timeout"])
            self.assertFalse(corrupt_timeout_record["extension"]["valid"])
            self.assertEqual(corrupt_timeout_record["extension"]["reason"],
                             "unsupported_version")

            after_fallback = panic_record.decode_region(
                Path(str(prefix) + "-timeout-after-fallback.bin").read_bytes())
            self.assertEqual(after_fallback["context"]["release_id"], "b" * 64)
            self.assertTrue(after_fallback["record_slots"][1]["boot_timeout"])
            self.assertEqual(after_fallback["record_slots"][1]["release_id"],
                             "e" * 64)

            replaced = panic_record.decode_region(
                Path(str(prefix) + "-timeout-replaced-old.bin").read_bytes())
            self.assertTrue(replaced["record_slots"][0]["boot_timeout"])
            self.assertEqual(replaced["record_slots"][0]["transaction_id"],
                             "d" * 64)
            self.assertTrue(replaced["record_slots"][1]["abort"])
            self.assertEqual(replaced["record_slots"][1]["pc"], 0x40044444)

            corrupt = bytearray(
                Path(str(prefix) + "-queue-copy-fault.bin").read_bytes())
            record_start = panic_record.CONTEXT_BYTES
            struct.pack_into("<H", corrupt,
                             record_start + 255 + 5, 99)
            record_bytes = bytearray(
                corrupt[record_start:record_start + panic_record.RECORD_BYTES])
            struct.pack_into("<I", record_bytes, 12,
                             panic_record._checksum(record_bytes))
            corrupt[record_start:record_start + panic_record.RECORD_BYTES] = record_bytes
            corrupt_record = panic_record.decode_region(corrupt)["records"][0]
            self.assertTrue(corrupt_record["valid"])
            self.assertFalse(corrupt_record["extension"]["valid"])
            self.assertEqual(corrupt_record["extension"]["reason"],
                             "unsupported_version")

    def test_patched_libc_abort_stages_context_before_system_handoff(self):
        if self.compiler is None:
            self.skipTest("a C compiler is required for the abort handoff witness")
        idf = Path(os.environ.get("COFFEE_PANIC_IDF_SOURCE", str(DEFAULT_IDF)))
        if not idf.is_dir():
            self.skipTest("pinned ESP-IDF source is not available for abort witness")
        relative_files = (
            Path("components/newlib/src/abort.c"),
            Path("components/esp_system/port/esp_system_chip.c"),
        )
        with tempfile.TemporaryDirectory(prefix="coffee-abort-handoff-") as temp:
            temp_path = Path(temp)
            idf_root = temp_path / "idf"
            for relative in relative_files:
                destination = idf_root / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                baseline = subprocess.run(
                    ["git", "-C", str(idf), "show",
                     "HEAD:" + relative.as_posix()],
                    check=True, capture_output=True)
                destination.write_bytes(baseline.stdout)
            subprocess.run(["git", "apply", "--unidiff-zero", "--check",
                            str(ABORT_CONTEXT_PATCH)], cwd=idf_root,
                           check=True, capture_output=True, text=True)
            subprocess.run(["git", "apply", "--unidiff-zero",
                            str(ABORT_CONTEXT_PATCH)], cwd=idf_root,
                           check=True, capture_output=True, text=True)

            host_libc = (idf_root / relative_files[0]).read_text(
                encoding="utf-8")
            width_assert = (
                '    _Static_assert(UINTPTR_MAX == 0xffffffff, '
                '"abort() assumes 32-bit addresses");\n')
            self.assertIn(width_assert, host_libc)
            host_libc = host_libc.replace(width_assert, "", 1)
            libc_source = temp_path / "abort_host.c"
            libc_source.write_text(host_libc, encoding="utf-8")

            include = temp_path / "include"
            (include / "soc").mkdir(parents=True)
            (include / "esp_attr.h").write_text(
                "#define IRAM_ATTR\n", encoding="ascii")
            (include / "esp_timer.h").write_text(
                "#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
                encoding="ascii")
            (include / "esp_system.h").write_text(
                "#include <stdint.h>\n"
                "void esp_system_abort(const char *) __attribute__((noreturn));\n"
                "char *itoa(int, char *, int);\n", encoding="ascii")
            (include / "esp_cpu.h").write_text(
                "#include <stdint.h>\nuint32_t esp_cpu_get_core_id(void);\n",
                encoding="ascii")
            (include / "soc" / "soc_caps.h").write_text(
                "#define SOC_CPU_CORES_NUM 2\n", encoding="ascii")
            harness = temp_path / "abort_handoff.c"
            harness.write_text(_LIBC_ABORT_HANDOFF_HARNESS, encoding="ascii")
            executable = temp_path / "abort_handoff"
            built = subprocess.run([
                self.compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-Wno-void-pointer-to-int-cast", "-fno-builtin",
                "-DCOFFEE_PANIC_RECORD_HOST_TEST",
                "-I", str(include), "-I", str(NATIVE),
                str(NATIVE / "coffee_panic_record.c"), str(libc_source),
                str(harness), "-o", str(executable),
            ], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            prefix = temp_path / "snapshot"
            completed = subprocess.run([str(executable), str(prefix)],
                                       cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

            decoded = panic_record.decode_region(
                Path(str(prefix) + "-libc-abort.bin").read_bytes())
            self.assertEqual(len(decoded["records"]), 1)
            record = decoded["records"][0]
            self.assertTrue(record["abort"])
            self.assertEqual(record["pc"], 0x40005678)
            context = record["extension"]["abort_context"]
            self.assertEqual(context["origin"], "libc_abort_callsite")
            self.assertEqual(context["uptime_us"], 765432109876)
            self.assertFalse(context["message_truncated"])
            match = re.fullmatch(
                r"abort\(\) was called at PC 0x([0-9a-f]+) on core 0",
                context["message"])
            self.assertIsNotNone(match, context["message"])
            self.assertEqual(context["caller_pc"], int(match.group(1), 16))

    def test_decoder_rejects_torn_checksum_and_non_exact_region(self):
        region = bytearray(1024)
        decoded = panic_record.decode_region(region)
        self.assertEqual(decoded["context"]["reason"], "uncommitted")
        self.assertTrue(all(slot["reason"] == "uncommitted"
                            for slot in decoded["record_slots"]))
        with self.assertRaisesRegex(ValueError, "exactly 1024"):
            panic_record.decode_region(region[:-4])

    def test_bootwatch_records_timeout_before_restarting_candidate(self):
        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        harness = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include "usb_ota_poc.h"
#include "coffee_ota_bootwatch.h"
typedef enum { ESP_OTA_IMG_UNDEFINED, ESP_OTA_IMG_PENDING_VERIFY } esp_ota_img_states_t;
typedef struct { int subtype; } esp_partition_t;
#define ESP_OK 0
#define ESP_PARTITION_SUBTYPE_APP_OTA_0 1
#define pdPASS 1
#define tskIDLE_PRIORITY 0
#define pdMS_TO_TICKS(t) (t)
#define ESP_LOGE(tag, format, ...) ((void)(tag), (void)(format))
static uint64_t now;
static const esp_partition_t running = {1};
static bool pending, start_failed, healthy, saved;
static int launches, stopped, restarts, delay_count;
static void (*task)(void *);
static coffee_usb_ota_poc_record_t boot_record;
static bool present, rtc_ok, deliberate;
static int stamped;
const char coffee_release_payload_id[] =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char other[] =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
coffee_usb_ota_poc_lookup_t seed_slots(coffee_usb_ota_poc_record_t *record) {
    if (!present) return COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
    *record = boot_record;
    return COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
}
bool coffee_panic_record_set_candidate_trial(const char *id,const char *release,
                                              uint32_t generation,uint8_t slot) {
    assert(!strcmp(id, other) && !strcmp(release, coffee_release_payload_id));
    assert(generation==boot_record.generation && slot==1);
    ++stamped;
    return rtc_ok;
}
static void candidate(const char *identity, bool fail_boot) {
    coffee_usb_ota_poc_upload_t upload;
    assert(coffee_usb_ota_poc_record_init(&boot_record, 100, other, other));
    assert(coffee_usb_ota_poc_begin_upload(&boot_record, 101, other,
                                          identity, fail_boot, &upload));
    assert(coffee_usb_ota_poc_finish_upload(&boot_record, &upload, 101, other, identity));
    assert(coffee_usb_ota_poc_prepare_activation(&boot_record));
    present=true;
}
int64_t esp_timer_get_time(void) { return now; }
const esp_partition_t *esp_ota_get_running_partition(void) { return &running; }
int esp_ota_get_state_partition(const esp_partition_t *part, esp_ota_img_states_t *state) {
    assert(part == &running);
    *state = pending ? ESP_OTA_IMG_PENDING_VERIFY : ESP_OTA_IMG_UNDEFINED;
    return ESP_OK;
}
int xTaskCreate(void (*entry)(void *),const char *name,int bytes,void *arg,int priority,void *handle) {
    (void)name; (void)bytes; (void)arg; (void)priority; (void)handle;
    ++launches; task=entry; return !start_failed;
}
void vTaskDelete(void *arg) { (void)arg; ++stopped; }
void vTaskDelay(uint32_t delay) {
    if (deliberate) {
        assert(delay==1000 && stamped==1 && launches==1);
        _Exit(0);
    }
    assert(delay==250 && ++delay_count<=600);
    now += delay*1000;
    if (healthy) pending=false;
}
bool coffee_panic_record_boot_timeout(uint32_t elapsed, uint32_t timeout) {
    assert(elapsed==150120 && timeout==150000 && !saved);
    saved=true;
    return false; // Failed RTC write must not defeat rollback.
}
void esp_restart(void) { assert(start_failed || saved); ++restarts; }
#define KV_READER
#include "usb_nvs_host.h"
#include "coffee_ota_bootwatch.c"
int main(int argc, char **argv) {
    (void)argv;
    if (argc==2) {
        pending=deliberate=true;
        candidate(coffee_release_payload_id,true);
        coffee_ota_watchdog_start();
        coffee_usb_ota_poc_test_hold_if_requested();
        return 2;
    }
    now = (1ULL<<32)-1000;
    coffee_ota_watchdog_start();
    coffee_usb_ota_poc_test_hold_if_requested();
    assert(!launches && !coffee_ota_watchdog_trial_active());
    candidate(other,false);
    coffee_usb_ota_poc_test_hold_if_requested();
    assert(!stamped && !coffee_ota_watchdog_trial_active());
    candidate(coffee_release_payload_id,true);
    coffee_usb_ota_poc_test_hold_if_requested();
    assert(stamped==1 && !coffee_ota_watchdog_trial_active());
    rtc_ok=true;
    coffee_usb_ota_poc_test_hold_if_requested();
    assert(stamped==2 && coffee_ota_watchdog_trial_active());
    present=false;
    coffee_usb_ota_poc_test_hold_if_requested();
    assert(stamped==2 && !coffee_ota_watchdog_trial_active());
    pending=start_failed=true;
    coffee_ota_watchdog_start();
    assert(launches==1 && restarts==1);
    start_failed=false;
    healthy=true;
    coffee_ota_watchdog_start();
    assert(coffee_ota_watchdog_trial_active());
    task(NULL);
    assert(stopped==1 && restarts==1 && !saved);
    healthy=false;
    delay_count=0;
    pending=true;
    now=(1ULL<<32)-1000;
    coffee_ota_watchdog_start();
    now+=120000;
    task(NULL);
    assert(stopped==1 && restarts==2 && saved);
    assert(coffee_usb_ota_poc_main_boot_elapsed_us()==150120000);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-ota-watchdog-") as directory:
            for name in ("esp_log.h", "esp_ota_ops.h", "esp_system.h", "esp_timer.h",
                         "freertos/FreeRTOS.h", "freertos/task.h"):
                stub = Path(directory) / name
                stub.parent.mkdir(exist_ok=True)
                stub.touch()
            path = Path(directory) / "watchdog.c"
            executable = Path(directory) / "watchdog"
            path.write_text(harness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-I", directory, "-I", str(NATIVE), str(path),
                "-I", str(ROOT / "tools/native_transport"),
                *rust_link_args(feature="watch-host"), "-o", str(executable)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

            # A requested failure parks only after installing the deadline.
            # The simulated task exits at the first one-second sleep.
            subprocess.run([str(executable), "hold"], cwd=ROOT, timeout=5, check=True)

    def test_raw_repl_reader_is_bounded_chunked_and_uses_machine_mem32(self):
        expected = bytes((index * 17) & 0xFF for index in range(1024))
        compile(panic_record.raw_read_script(0, 32),
                "panic_memory_read.py", "exec")

        class Session:
            def __init__(self, native_supported):
                self.closed = False
                self.code = None
                self.native_supported = native_supported

            def enter(self):
                pass

            def start_script(self, code):
                self.code = code

            def read_script_result(self, output_limit):
                self.assert_output_limit = output_limit
                offset = int(re.search(r"CPR:(\d+):", self.code).group(1))
                count = int(re.search(r"range\((\d+)\)", self.code).group(1))
                if self.native_supported:
                    return ("CPR:%d:B:%s" %
                            (offset, expected[offset * 4:(offset + count) * 4].hex())).encode()
                words = [struct.unpack_from("<I", expected,
                                            (offset + index) * 4)[0]
                         for index in range(count)]
                return ("CPR:%d:W:%s" %
                        (offset, "".join("%08x" % word for word in words))).encode()

            def close(self):
                self.closed = True

        sessions = []

        def factory(port):
            session = Session(port == "new")
            sessions.append(session)
            return session

        raw = panic_record.read_region_via_raw_repl("old", factory)
        self.assertEqual(raw, expected)
        self.assertTrue(sessions[-1].closed)
        self.assertEqual(panic_record.read_region_via_raw_repl("new", factory),
                         expected)
        self.assertTrue(sessions[-1].closed)
        self.assertEqual(len(sessions), 2)
        self.assertIn("machine.mem32[%d + i * 4]" % panic_record.RTC_ADDRESS,
                      panic_record.raw_read_script(0, 32))
        self.assertIn("coffee_uart.panic_snapshot()",
                      panic_record.raw_read_script(0, 32))
        with self.assertRaisesRegex(ValueError, "invalid panic-region"):
            panic_record.raw_read_script(256, 1)

    def test_workspace_snapshot_reader_uses_eight_bounded_chunks(self):
        expected = bytes((index * 17) & 0xFF for index in range(1024))
        chunks = []

        class Client:
            def __init__(self):
                self.codes = []

            def execute(self, code):
                self.codes.append(code)
                offset = (len(self.codes) - 1) * 32
                payload = expected[offset * 4:(offset + 32) * 4]
                return {"status": "ok", "output_truncated": False,
                        "output": "CPR:%d:B:%s" % (offset, payload.hex())}

        client = Client()
        raw = panic_record.read_region_via_workspace(
            client, on_chunk=lambda offset, count: chunks.append((offset, count)))
        self.assertEqual(raw, expected)
        self.assertEqual(len(client.codes), 8)
        self.assertEqual(chunks, [(offset, 32) for offset in range(0, 256, 32)])
        self.assertTrue(all(len(code.encode("utf-8")) <= 4096
                            for code in client.codes))
        self.assertTrue(all("coffee_uart.panic_snapshot()" in code
                            and "machine.mem32" in code for code in client.codes))

        class LegacyWorkspaceClient:
            calls = 0

            def execute(self, _code):
                offset = type(self).calls * 32
                type(self).calls += 1
                words = [struct.unpack_from("<I", expected,
                                            (offset + index) * 4)[0]
                         for index in range(32)]
                return {"status": "ok", "output_truncated": False,
                        "output": "CPR:%d:W:%s" %
                                  (offset, "".join("%08x" % word
                                                   for word in words))}

        self.assertEqual(panic_record.read_region_via_workspace(
            LegacyWorkspaceClient()), expected)
        self.assertEqual(LegacyWorkspaceClient.calls, 8)

        class TruncatedClient:
            calls = 0

            def execute(self, _code):
                self.calls += 1
                return {"status": "ok", "output_truncated": True}

        truncated = TruncatedClient()
        with self.assertRaisesRegex(panic_record.OtaUsbError, "truncated"):
            panic_record.read_region_via_workspace(truncated)
        self.assertEqual(truncated.calls, 1)

    def test_project_patch_reserves_exact_shared_tail_and_builds_both_hooks(self):
        patch = PATCH.read_text(encoding="utf-8")
        self.assertIn(".coffee_panic_rtc 0x50001C00 (NOLOAD)", patch)
        self.assertIn("SIZEOF(.coffee_panic_rtc) == 0x400", patch)
        for section in (".rtc.data", ".rtc.bss", ".rtc_noinit",
                        ".rtc.force_slow", "rtc_reserved_seg"):
            self.assertIn(section, patch)
        self.assertIn("ORIGIN(rtc_slow_seg) <= 0x50001C00", patch)
        self.assertIn("0x50002000 <= ORIGIN(rtc_slow_seg) + LENGTH", patch)
        system_abort = (ROOT / "firmware" / "native_transport" /
                        "coffee-panic-abort-context.patch").read_text(
                            encoding="utf-8")
        self.assertIn("components/esp_system/port/esp_system_chip.c",
                      system_abort)
        self.assertIn("coffee_panic_record.c",
                      (ROOT / "firmware" / "recovery" / "main" /
                       "CMakeLists.txt").read_text(encoding="utf-8"))
        self.assertIn("coffee_panic_record.c",
                      (NATIVE / "micropython.cmake").read_text(encoding="utf-8"))
        recovery_main = (ROOT / "firmware" / "recovery" / "main" /
                         "recovery_main.c").read_text(encoding="utf-8")
        self.assertLess(recovery_main.index("coffee_panic_record_prepare_boot();"),
                        recovery_main.index("nvs_flash_init()"))

    def test_panic_capture_is_IRAM_bounded_and_never_unwinds_stack(self):
        source = (NATIVE / "coffee_panic_record.c").read_text(encoding="utf-8")
        start = source.index("static uint16_t IRAM_ATTR extension_read_u16(")
        end = source.index("\nconst uint8_t *coffee_panic_record_snapshot", start)
        capture = source[start:end]
        for forbidden in ("malloc", "memcpy", "portENTER", "xSemaphore",
                          "printf", "esp_log", "nvs_", "fopen", "backtrace"):
            self.assertNotIn(forbidden, capture)
        self.assertIn("coffee_panic_region.records[core]", capture)
        self.assertIn("COFFEE_PANIC_WRITING_MAGIC", capture)
        for helper in ("panic_memory_barrier", "checksum_bytes", "field_terminated",
                       "context_valid", "record_valid", "copy_record_identity",
                       "extension_clear", "extension_begin_layout",
                       "extension_header_matches", "extension_pending",
                       "extension_write_registers", "extension_begin_abort",
                       "coffee_panic_record_abort_context",
                       "coffee_panic_record_queue_copy_fault"):
            self.assertRegex(source, r"IRAM_ATTR\s+" + helper + r"\s*\(")

    def test_hook_patch_applies_to_pinned_idf_and_captures_post_normalization_frame(self):
        idf = Path(os.environ.get("COFFEE_PANIC_IDF_SOURCE", str(DEFAULT_IDF)))
        if not idf.is_dir():
            self.skipTest("pinned ESP-IDF source is not available for patch preflight")
        relative_files = (
            Path("components/esp_system/panic.c"),
            Path("components/esp_system/ld/esp32s3/sections.ld.in"),
            Path("components/freertos/FreeRTOS-Kernel/queue.c"),
            Path("components/newlib/src/abort.c"),
            Path("components/esp_system/port/esp_system_chip.c"),
            Path("components/esp_timer/src/esp_timer_impl_systimer.c"),
            Path("components/esp_system/port/arch/xtensa/panic_arch.c"),
        )
        with tempfile.TemporaryDirectory(prefix="coffee-panic-idf-patch-") as temp:
            root = Path(temp)
            for relative in relative_files:
                destination = root / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                baseline = subprocess.run(
                    ["git", "-C", str(idf), "show",
                     "HEAD:" + relative.as_posix()],
                    capture_output=True, check=False)
                if baseline.returncode == 0:
                    destination.write_bytes(baseline.stdout)
                elif (idf / relative).is_file():
                    shutil.copyfile(idf / relative, destination)
                else:
                    self.skipTest("pinned ESP-IDF source file is unavailable: " +
                                  relative.as_posix())
            subprocess.run(["git", "apply", "--unidiff-zero", "--check",
                            str(PATCH)],
                           cwd=root, check=True, capture_output=True, text=True)
            subprocess.run(["git", "apply", "--unidiff-zero", str(PATCH)],
                           cwd=root, check=True, capture_output=True, text=True)
            for overlay in (REGISTER_PATCH, ABORT_CONTEXT_PATCH,
                            QUEUE_DIAGNOSTIC_PATCH, CALLERS_PATCH):
                subprocess.run(["git", "apply", "--unidiff-zero", "--check",
                                str(overlay)],
                               cwd=root, check=True, capture_output=True,
                               text=True)
                subprocess.run(["git", "apply", "--unidiff-zero", str(overlay)], cwd=root,
                               check=True, capture_output=True, text=True)
            panic_source = (root / relative_files[0]).read_text(encoding="utf-8")
            normalized = panic_source.index(
                "info->exception = PANIC_EXCEPTION_ABORT;")
            capture = panic_source.index(
                "coffee_panic_record_capture_with_registers(", normalized)
            self.assertGreater(capture, normalized)
            for field in ("pc", "a1", "a0", "ps", "exccause", "excvaddr", "sar"):
                self.assertIn("coffee_frame->" + field,
                              panic_source[capture:capture + 1700])
            self.assertIn("offsetof(XtExcFrame, a2)",
                          panic_source[capture:capture + 1700])
            self.assertIn("COFFEE_ASSERT_REGISTER_PAIR(a14, a15)",
                          panic_source)
            abort_source = (root / relative_files[3]).read_text(encoding="utf-8")
            self.assertIn("__builtin_return_address(0) - 3", abort_source)
            abort_capture = abort_source.index(
                "coffee_panic_record_abort_context(")
            abort_wrapper = abort_source.index("esp_system_abort(buf);")
            self.assertLess(abort_capture, abort_wrapper)
            self.assertIn("core_id, caller_pc, buf",
                          abort_source[abort_capture:abort_wrapper])
            system_source = (root / relative_files[4]).read_text(
                encoding="utf-8")
            system_start = system_source.index(
                "void __attribute__((noreturn)) esp_system_abort(")
            system_capture = system_source.index(
                "coffee_panic_record_abort_context(", system_start)
            system_panic = system_source.index("panic_abort(details);",
                                               system_start)
            self.assertLess(system_capture, system_panic)
            self.assertIn("caller_pc, details, 0U",
                          system_source[system_capture:system_panic])
            timer_source = (root / relative_files[5]).read_text(
                encoding="utf-8")
            self.assertIn(
                "int64_t ESP_TIMER_IRAM_ATTR esp_timer_impl_get_time(void)",
                timer_source)
            self.assertIn(
                'esp_timer_get_time(void) __attribute__((alias("esp_timer_impl_get_time")))',
                timer_source)
            linker = (root / relative_files[1]).read_text(encoding="utf-8")
            self.assertIn(".coffee_panic_rtc 0x50001C00 (NOLOAD)", linker)
            self.assertIn("coffee panic RTC region overlaps RTC noinit", linker)
            queue_source = (root / relative_files[2]).read_text(encoding="utf-8")
            helper_start = queue_source.index(
                "static void IRAM_ATTR __attribute__((cold, noinline, noreturn))\n"
                "prvCoffeeQueueNullItemFault")
            helper_end = queue_source.index(
                "\n}\n\nstatic BaseType_t prvCopyDataToQueue", helper_start) + 2
            fault_helper = queue_source[helper_start:helper_end]
            self.assertIn("IRAM_ATTR", fault_helper)
            self.assertIn("cold, noinline, noreturn", fault_helper)
            self.assertIn("xPortGetCoreID()", fault_helper)
            self.assertIn("coffee_panic_record_queue_copy_fault(", fault_helper)
            self.assertIn("xTaskGetCurrentTaskHandle()", fault_helper)
            self.assertIn("caller_pc", fault_helper)
            self.assertIn("abort();", fault_helper)
            copy = queue_source[queue_source.rindex(
                "static BaseType_t prvCopyDataToQueue"):]
            zero_size_branch = copy.index(
                "if( pxQueue->uxItemSize == ( UBaseType_t ) 0 )")
            null_check = copy.index("pvItemToQueue == NULL")
            helper_call = copy.index("prvCoffeeQueueNullItemFault(", null_check)
            first_copy = copy.index("memcpy(", helper_call)
            self.assertLess(zero_size_branch, null_check)
            self.assertLess(null_check, helper_call)
            self.assertLess(helper_call, first_copy)
            self.assertIn("else if( ( pxQueue->uxItemSize != ( UBaseType_t ) 0 ) &&",
                          copy[zero_size_branch:null_check])
            hot_branch = copy[null_check:first_copy]
            self.assertIn("caller_pc", hot_branch)
            self.assertNotIn("__builtin_return_address( 0 )", hot_branch)
            self.assertEqual(hot_branch[hot_branch.index(
                "prvCoffeeQueueNullItemFault("):].split(");", 1)[0].count(","), 2)
            for cold_operation in ("coffee_panic_record_queue_copy_fault(",
                                   "xTaskGetCurrentTaskHandle()", "abort();",
                                   "ucQueueType", "uxLength"):
                self.assertNotIn(cold_operation, hot_branch)

            send_start = queue_source.index("BaseType_t xQueueGenericSend(")
            send_end = queue_source.index(
                "BaseType_t xQueueGenericSendFromISR(", send_start)
            send_source = queue_source[send_start:send_end]
            self.assertEqual(send_source.count(
                "__builtin_return_address( 0 )"), 2)
            self.assertEqual(send_source.count("prvCopyDataToQueue("), 2)

            for caller in ("BaseType_t xQueueGenericSendFromISR(",
                           "BaseType_t xQueueCRSend(",
                           "BaseType_t xQueueCRSendFromISR("):
                caller_start = queue_source.index(caller)
                copy_call = queue_source.index("prvCopyDataToQueue(", caller_start)
                call_end = queue_source.index(";", copy_call)
                self.assertIn("__builtin_return_address( 0 )",
                              queue_source[copy_call:call_end], caller)

            queue_set_start = queue_source.index(
                "static BaseType_t prvNotifyQueueSetContainer( const Queue_t * const pxQueue )\n    {")
            queue_set_copy = queue_source.index(
                "prvCopyDataToQueue(", queue_set_start)
            queue_set_end = queue_source.index(";", queue_set_copy)
            self.assertIn("queueSEND_TO_BACK, 0U",
                          queue_source[queue_set_copy:queue_set_end])


if __name__ == "__main__":
    unittest.main()
