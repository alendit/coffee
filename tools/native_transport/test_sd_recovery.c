// Exercise the installed SD recovery transaction, file verifier, real
// journal writes and readback. Only the board and mount point are simulated.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ota_journal.h"
#include "usb_ota_poc_nvs.h"

#define IMAGE_CHUNK_BYTES 16384
#define OTA_DIRECTORY "."
#define ESP_OK 0
#define ESP_LOGE(tag, fmt, ...) ((void)fprintf(stderr, fmt "\n", __VA_ARGS__))
#define ESP_LOGI ESP_LOGE
#define ESP_IMAGE_VERIFY_SILENT 0

static const char *relative(const char *path) {
    assert(strncmp(path, "/sd/coffee-ota/", 15) == 0);
    return path + 15;
}

#define stat(p, info) stat(relative(p), info)
#define fopen(p, mode) fopen(relative(p), mode)
#include "recovery_image_verifier.c"
#undef fopen
#undef stat

typedef uint32_t esp_ota_handle_t;
typedef struct { uint32_t address, size; } esp_partition_t;
typedef struct { uint32_t offset, size; } esp_partition_pos_t;
typedef struct { uint32_t image_len; } esp_image_metadata_t;
typedef enum { ESP_OTA_IMG_NEW, ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID,
               ESP_OTA_IMG_INVALID, ESP_OTA_IMG_ABORTED } esp_ota_img_states_t;
static const esp_partition_t partition = { 0x10000, 0xe00000 };
static const esp_partition_t *s_main_partition = &partition;
static uint8_t flash[70000], scratch[IMAGE_CHUNK_BYTES];
static uint32_t size, offset, expected, begins, aborts, ends, selected, yields;
static bool fail_write, fail_end, fail_readback, fail_select, writing;
static esp_ota_img_states_t state = ESP_OTA_IMG_INVALID;

static int esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *out) {
    assert(p == &partition);
    *out = state;
    return ESP_OK;
}
static int esp_image_verify(int mode, const esp_partition_pos_t *p, esp_image_metadata_t *m) {
    assert(mode == 0 && p->offset == partition.address && p->size == partition.size);
    m->image_len = size;
    return size ? ESP_OK : -1;
}
static int esp_partition_read(const esp_partition_t *p, uint32_t at, void *out, uint32_t len) {
    assert(p == &partition && len <= IMAGE_CHUNK_BYTES && at + len <= size);
    memcpy(out, flash + at, len);
    if (fail_readback && at == 0) ((uint8_t *)out)[1] ^= 1;
    return ESP_OK;
}
static int esp_ota_begin(const esp_partition_t *p, uint32_t count, esp_ota_handle_t *handle) {
    assert(!writing && p == &partition && count <= sizeof(flash));
    *handle = ++begins;
    writing = true;
    expected = count;
    offset = size = 0;
    state = ESP_OTA_IMG_NEW;
    return ESP_OK;
}
static int esp_ota_write(esp_ota_handle_t h, const void *bytes, uint32_t count) {
    assert(writing && h == begins && count <= IMAGE_CHUNK_BYTES && offset + count <= expected);
    if (fail_write && offset != 0) return -1;
    memcpy(flash + offset, bytes, count);
    offset += count;
    return ESP_OK;
}
static int esp_ota_abort(esp_ota_handle_t h) {
    assert(writing && h == begins);
    writing = false;
    ++aborts;
    return ESP_OK;
}
static int esp_ota_end(esp_ota_handle_t h) {
    assert(writing && h == begins && offset == expected);
    writing = false;
    ++ends;
    if (fail_end) return -1;
    size = offset;
    return ESP_OK;
}
#include "recovery_sd_io.inc.h"
extern int32_t coffee_recover_sd(uint8_t *block, int32_t *error, const char **detail);

const char *coffee_host_journal_path(const char *path, bool write) {
    (void)write;
    if (path[0] != '/') return path;
    assert(strncmp(path, "/sd/coffee-ota/journal.", 23) == 0);
    return path + 15;
}

static coffee_ota_record_t durable(void) {
    coffee_ota_journal_slots_t slots;
    coffee_ota_journal_load_result_t info;
    assert(coffee_ota_journal_load_detailed("journal.0", "journal.1", &slots, &info));
    int slot = info.selected_slot;
    assert(slot == 0 || slot == 1);
    return slots.slots[slot];
}
static int lookup;
static unsigned erases;
static char good_path[80];
static coffee_usb_ota_poc_record_t authority;
void coffee_recovery_yield_image(void) { ++yields; }
static bool select_main(void) {
    if (lookup == 1) {
        ++selected;
        return true;
    }
    assert(!writing && size != 0);
    ++selected;
    coffee_ota_record_t r = durable();
    assert(r.phase == COFFEE_OTA_PHASE_MAIN_SELECTED ||
           r.phase == COFFEE_OTA_PHASE_RESTORE_SELECTED);
    return !fail_select;
}
#include "recovery_boot_witness.inc.h"

static const char *attempt(int code, int error) {
    int32_t actual = -1;
    const char *detail = NULL;
    yields = 0;
    assert(coffee_recover_sd(scratch, &actual, &detail) == code);
    assert(actual == error && !writing && begins == ends + aborts);
    return detail;
}

int main(int argc, char **argv) {
    assert(argc == 5);
    char id[65] = {0}, previous[65] = {0}, candidate[65] = {0};
    memset(id, 'a', 64);
    memset(previous, 'b', 64);
    memset(candidate, 'c', 64);
    coffee_ota_record_t r;
    assert(coffee_ota_record_init(&r, id, previous, candidate, atoi(argv[1]), argv[2]));
    r.phase = COFFEE_OTA_PHASE_BACKUP_VERIFIED;
    r.backup_bytes = atoi(argv[3]);
    memcpy(r.backup_sha256, argv[4], 65);
    coffee_ota_record_seal(&r);
    assert(attempt(-2, 0) != NULL && begins == 0);
    assert(coffee_ota_journal_write("journal.0", &r));

    char backup[80];
    snprintf(backup, sizeof(backup), "%s.backup", id);
    assert(rename(backup, "hidden") == 0);
    assert(strcmp(attempt(-1, COFFEE_OTA_ERROR_BACKUP_INVALID), "file size/stat") == 0);
    assert(rename("hidden", backup) == 0);
    assert(begins == 0 && durable().generation == r.generation);

    // Reject a failed intent write before beginning any erase.
    assert(mkdir("journal.1", 0700) == 0);
    assert(!attempt(-1, COFFEE_OTA_ERROR_JOURNAL));
    assert(begins == 0 && durable().generation == r.generation);
    assert(rmdir("journal.1") == 0);
    fail_write = true;
    assert(!attempt(-1, COFFEE_OTA_ERROR_COPY));
    assert(aborts == 1 && ends == 0 && durable().phase == COFFEE_OTA_PHASE_MAIN_COPYING);
    fail_write = false;
    fail_end = true;
    assert(!attempt(-1, COFFEE_OTA_ERROR_COPY));
    assert(aborts == 1 && ends == 1);
    fail_end = false;
    fail_readback = true;
    assert(!attempt(-1, COFFEE_OTA_ERROR_FLASH_VERIFY));
    assert(selected == 0 && durable().phase == COFFEE_OTA_PHASE_MAIN_COPYING);
    fail_readback = false;
    fail_select = true;
    assert(!attempt(-1, COFFEE_OTA_ERROR_BOOT_SELECT));
    assert(yields == 6 && selected == 1 && size == r.candidate_bytes);
    fail_select = false;
    state = ESP_OTA_IMG_PENDING_VERIFY;
    assert(!attempt(COFFEE_OTA_RESULT_WAIT, 0));
    assert(selected == 1 && begins == 4);
    state = ESP_OTA_IMG_ABORTED;
    assert(!attempt(COFFEE_OTA_RESULT_REBOOT_RESTORED, 0));
    assert(selected == 2 && size == r.backup_bytes && begins == 5);
    assert(durable().phase == COFFEE_OTA_PHASE_RESTORE_SELECTED);
    assert(memcmp(flash + 32 + 65529 + 18, previous, 64) == 0);
    strcpy(good_path, backup);
    assert(coffee_usb_ota_poc_record_init(&authority, r.backup_bytes,
                                           r.backup_sha256, previous));
    replay_boot();
    return 0;
}
