#include "ota_journal.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

static bool write_raw_record(const char *path,
                             const coffee_ota_record_t *record,
                             size_t bytes, bool trailing_byte) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) return false;
    bool ok = fwrite(record, 1, bytes, file) == bytes;
    if (ok && trailing_byte) {
        const unsigned char extra = 0xa5;
        ok = fwrite(&extra, 1, 1, file) == 1;
    }
    if (fclose(file) != 0) ok = false;
    return ok;
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    char paths[2][512];
    snprintf(paths[0], sizeof(paths[0]), "%s/journal.0", argv[1]);
    snprintf(paths[1], sizeof(paths[1]), "%s/journal.1", argv[1]);
    coffee_ota_record_t next = {0}, slots[2] = {{0}}, selected = {0};
    const char *id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    CHECK(coffee_ota_record_init(&next, id, id, id, 1024, id));
    unsigned active = 0;
    // Reuse both destination paths repeatedly; FAT does not support replacing
    // either existing name via rename. This path performs no renames at all.
    for (unsigned generation = 1; generation <= 20; ++generation) {
        next.generation = generation;
        coffee_ota_record_seal(&next);
        unsigned inactive = active ^ 1U;
        CHECK(coffee_ota_journal_write(paths[inactive], &next));
        bool valid[2] = {
            coffee_ota_journal_read(paths[0], &slots[0]),
            coffee_ota_journal_read(paths[1], &slots[1]),
        };
        CHECK(coffee_ota_record_select(valid[0] ? &slots[0] : NULL,
                                      valid[1] ? &slots[1] : NULL,
                                      &selected, &active));
        CHECK(active == inactive && selected.generation == generation);
    }
    unsigned inactive = active ^ 1U;
    // Simulate power loss immediately after truncate and during a partial
    // record write. The active generation must remain selectable in each case.
    for (size_t bytes = 0; bytes < sizeof(next); bytes += 17) {
        FILE *file = fopen(paths[inactive], "wb");
        CHECK(file != NULL);
        CHECK(fwrite(&next, 1, bytes, file) == bytes);
        CHECK(fclose(file) == 0);
        CHECK(!coffee_ota_journal_read(paths[inactive], &slots[inactive]));
        CHECK(coffee_ota_journal_read(paths[active], &slots[active]));
        CHECK(coffee_ota_record_select(active == 0 ? &slots[0] : NULL,
                                      active == 1 ? &slots[1] : NULL,
                                      &selected, NULL));
        CHECK(selected.generation == 20);
    }
    next.crc32 ^= 1;
    CHECK(!coffee_ota_journal_write(paths[inactive], &next));
    CHECK(coffee_ota_journal_read(paths[active], &selected));
    CHECK(selected.generation == 20);

    char diagnostic_paths[2][512];
    snprintf(diagnostic_paths[0], sizeof(diagnostic_paths[0]),
             "%s/diagnostic.0", argv[1]);
    snprintf(diagnostic_paths[1], sizeof(diagnostic_paths[1]),
             "%s/diagnostic.1", argv[1]);
    coffee_ota_record_t diagnostic_record = {0};
    coffee_ota_journal_slots_t workspace = {0};
    coffee_ota_record_t invalid_record = {0};
    coffee_ota_record_t conflicting_record = {0};
    coffee_ota_journal_load_result_t diagnostic = {0};
    char diagnostic_error[128] = {};
    CHECK(coffee_ota_record_init(&diagnostic_record, id, id, id, 1024, id));

    CHECK(!coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.selection == COFFEE_OTA_JOURNAL_SELECTION_NO_VALID_SLOT);
    CHECK(diagnostic.slots[0].status == COFFEE_OTA_JOURNAL_READ_MISSING);
    CHECK(diagnostic.slots[0].error_number == ENOENT &&
          diagnostic.slots[0].bytes_read == 0);
    CHECK(diagnostic.slots[1].status == COFFEE_OTA_JOURNAL_READ_MISSING);
    CHECK(coffee_ota_journal_format_load_error(
              &diagnostic, 2048, 8192, 4096,
              diagnostic_error, sizeof(diagnostic_error)) <
          sizeof(diagnostic_error));
    CHECK(strstr(diagnostic_error, "s0=missing/2/0") != NULL);
    CHECK(strstr(diagnostic_error, "sel=no-valid") != NULL);
    CHECK(strstr(diagnostic_error,
                 "stack_min=2048 heap=8192/4096") != NULL);

    CHECK(coffee_ota_journal_write(diagnostic_paths[0], &diagnostic_record));
    CHECK(write_raw_record(diagnostic_paths[1], &diagnostic_record, 17, false));
    CHECK(coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.selection == COFFEE_OTA_JOURNAL_SELECTION_SLOT0);
    CHECK(diagnostic.selected_slot == 0 &&
          workspace.slots[diagnostic.selected_slot].generation == diagnostic_record.generation);
    CHECK(diagnostic.slots[1].status == COFFEE_OTA_JOURNAL_READ_SHORT &&
          diagnostic.slots[1].bytes_read == 17);
    CHECK(coffee_ota_journal_format_load_error(
              &diagnostic, 1234, 9999, 8888,
              diagnostic_error, sizeof(diagnostic_error)) <
          sizeof(diagnostic_error));
    CHECK(strstr(diagnostic_error, "s1=short/0/17") != NULL);
    CHECK(strstr(diagnostic_error, "sel=slot0") != NULL);
    CHECK(strstr(diagnostic_error,
                 "stack_min=1234 heap=9999/8888") != NULL);

    CHECK(coffee_ota_journal_write(diagnostic_paths[1], &diagnostic_record));
    coffee_ota_journal_test_fail_next(
        COFFEE_OTA_JOURNAL_TEST_FAIL_READ, EIO, 13);
    CHECK(coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.selection == COFFEE_OTA_JOURNAL_SELECTION_SLOT1);
    CHECK(diagnostic.slots[0].status == COFFEE_OTA_JOURNAL_READ_ERROR);
    CHECK(diagnostic.slots[0].error_number == EIO &&
          diagnostic.slots[0].bytes_read == 13);
    CHECK(diagnostic.slots[1].status == COFFEE_OTA_JOURNAL_READ_OK);
    CHECK(diagnostic.selected_slot == 1 &&
          workspace.slots[diagnostic.selected_slot].generation == diagnostic_record.generation);

    CHECK(write_raw_record(diagnostic_paths[1], &diagnostic_record, 17, false));
    coffee_ota_journal_test_fail_next(
        COFFEE_OTA_JOURNAL_TEST_FAIL_READ, EIO, 13);
    CHECK(!coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.selection == COFFEE_OTA_JOURNAL_SELECTION_NO_VALID_SLOT);
    CHECK(diagnostic.slots[0].status == COFFEE_OTA_JOURNAL_READ_ERROR);
    CHECK(diagnostic.slots[0].error_number == EIO &&
          diagnostic.slots[0].bytes_read == 13);
    CHECK(coffee_ota_journal_format_load_error(
              &diagnostic, 1200, 7000, 3000,
              diagnostic_error, sizeof(diagnostic_error)) <
          sizeof(diagnostic_error));
    CHECK(strstr(diagnostic_error, "s0=read/5/13") != NULL);
    CHECK(strstr(diagnostic_error, "s1=short/0/17") != NULL);

    coffee_ota_journal_test_fail_next(
        COFFEE_OTA_JOURNAL_TEST_FAIL_OPEN, ENFILE, 0);
    CHECK(!coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.slots[0].status == COFFEE_OTA_JOURNAL_READ_OPEN_ERROR);
    CHECK(diagnostic.slots[0].error_number == ENFILE &&
          diagnostic.slots[0].bytes_read == 0);

    coffee_ota_journal_test_fail_next(
        COFFEE_OTA_JOURNAL_TEST_FAIL_CLOSE, EIO, 0);
    CHECK(!coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.slots[0].status == COFFEE_OTA_JOURNAL_READ_CLOSE_ERROR);
    CHECK(diagnostic.slots[0].error_number == EIO &&
          diagnostic.slots[0].bytes_read == sizeof(diagnostic_record));

    invalid_record = diagnostic_record;
    invalid_record.crc32 ^= 1;
    CHECK(write_raw_record(diagnostic_paths[0], &invalid_record,
                           sizeof(invalid_record), false));
    CHECK(!coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.slots[0].status ==
          COFFEE_OTA_JOURNAL_READ_INVALID_RECORD);
    CHECK(diagnostic.slots[0].bytes_read == sizeof(diagnostic_record));

    CHECK(write_raw_record(diagnostic_paths[0], &diagnostic_record,
                           sizeof(diagnostic_record), true));
    CHECK(!coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.slots[0].status == COFFEE_OTA_JOURNAL_READ_TRAILING);
    CHECK(diagnostic.slots[0].bytes_read == sizeof(diagnostic_record) + 1);

    CHECK(coffee_ota_journal_write(diagnostic_paths[0], &diagnostic_record));
    conflicting_record = diagnostic_record;
    conflicting_record.candidate_bytes += 1;
    coffee_ota_record_seal(&conflicting_record);
    CHECK(coffee_ota_journal_write(diagnostic_paths[1], &conflicting_record));
    CHECK(!coffee_ota_journal_load_detailed(
        diagnostic_paths[0], diagnostic_paths[1], &workspace,
        &diagnostic));
    CHECK(diagnostic.slots[0].status == COFFEE_OTA_JOURNAL_READ_OK &&
          diagnostic.slots[1].status == COFFEE_OTA_JOURNAL_READ_OK);
    CHECK(diagnostic.selection == COFFEE_OTA_JOURNAL_SELECTION_CONFLICT);

    // A complete write is insufficient when persistence or the independent
    // readback fails. Neither failure may be reported as a successful commit.
    coffee_ota_journal_test_fail_next(COFFEE_OTA_JOURNAL_TEST_FAIL_SYNC, EIO, 0);
    CHECK(!coffee_ota_journal_write(diagnostic_paths[1], &conflicting_record));
    coffee_ota_journal_test_fail_next(COFFEE_OTA_JOURNAL_TEST_FAIL_READ, EIO, 13);
    CHECK(!coffee_ota_journal_write(diagnostic_paths[1], &conflicting_record));
    CHECK(coffee_ota_journal_read(diagnostic_paths[0], &selected));
    CHECK(memcmp(&selected, &diagnostic_record, sizeof(selected)) == 0);

    // The controller sees a bounded diagnostic and the full required length.
    char tiny[12];
    memset(tiny, 'x', sizeof(tiny));
    size_t length = coffee_ota_journal_format_load_error(
        &diagnostic, 112, 913, 511, diagnostic_error, sizeof(diagnostic_error));
    CHECK(length == strlen(diagnostic_error));
    CHECK(length == coffee_ota_journal_format_load_error(
        &diagnostic, 112, 913, 511, tiny, sizeof(tiny)));
    CHECK(!memcmp(tiny, diagnostic_error, sizeof(tiny) - 1) && tiny[sizeof(tiny) - 1] == 0);
    puts("journal slot reuse, torn-write recovery, and diagnostic failures passed");
    return 0;
}
