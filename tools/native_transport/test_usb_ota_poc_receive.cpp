// USB and SD updates through the storage worker, real socket pair and local files.
#include "usb_ota_poc.h"
#include "coffee_usb_wire.h"
#include "usb_sender_host.h"
#include "ota_journal.h"
#include "network_stream.h"
#include "data_plane.h"
#include "data_job_slot.h"
#include "ota_display.h"
#include "coffee_text.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <string>
#include <cerrno>
#include <thread>
#include <unistd.h>
#include <vector>

// The harness runs in its own temporary directory. Only the mount prefix
// changes, so stat, close, rename and reopening see the same files.
static const char *local_path(const char *path) {
    assert(!strncmp(path, "/sd/coffee-ota", 14) && !strstr(path, ".."));
    return path + 4;
}
static constexpr size_t kOtaDmaBufferBytes = 4096;
static std::vector<size_t> stage_writes;
static void *bounce;
static bool mounted = true, reject_rename;
static uint32_t removed;
static int ignore_remove(const char *path) {
    if (strstr(path, ".part") || strstr(path, ".tmp")) return unlink(local_path(path));
    assert(!strcmp(path, COFFEE_USB_OTA_POC_SLOT1_PATH));
    ++removed;
    return 0;
}
#define remove ignore_remove

struct mbedtls_sha256_context {
    std::vector<uint8_t> bytes;
    bool active;
};

static const char kGoodSha[] =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char kGoodRelease[] =
    "1111111111111111111111111111111111111111111111111111111111111111";
static const char kCandidateRelease[] =
    "2222222222222222222222222222222222222222222222222222222222222222";
static const uint8_t kImage[20] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
    10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
};
#include "shot_storage.hpp"
static uint8_t *client_block;
static uint32_t client_lease, client_offset;
static FILE *s_usb_ota_poc_receive_file = nullptr;
static mbedtls_sha256_context s_usb_ota_poc_receive_hash = {};
static int s_lock = 0;
static bool refuse_send, delay_send, change_running_at_delivery;
static OtaCommand deferred;
static void *s_ota_queue = &deferred;
static uint32_t opened, hash_calls;
static uint32_t s_http_job_id = 0;
static uint8_t s_http_job_state = 0;
static uint32_t s_sync_calls = 0;
static uint32_t s_write_calls = 0;
static uint32_t s_free_calls = 0;
static uint32_t s_persist_calls = 0;
static bool s_fail_short_write = false;
static bool hash_initialized, fail_hash_start, fail_close, fail_open;
static bool s_fail_hash_update = false;
static bool s_fail_sync = false;
static bool s_fail_persist = false;
static uint64_t s_clock_us = 100;
#define portENTER_CRITICAL(lock) assert(++*(lock) == 1)
#define portEXIT_CRITICAL(lock) assert(--*(lock) == 0)
#define pdMS_TO_TICKS(ms) (ms)
#define pdTRUE 1

static size_t (*s_real_fwrite)(const void *, size_t, size_t, FILE *) = &fwrite;
#define fwrite test_fwrite
static size_t test_fwrite(const void *data, size_t size, size_t count,
                          FILE *file) {
    assert(!s_lock);
    if (coffee_update_slots(nullptr) == COFFEE_USB_OTA_POC_LOOKUP_ABSENT &&
        coffee_update_streaming()) {
        assert(!bounce || bounce == data);
        stage_writes.push_back(size * count);
    }
    ++s_write_calls;
    s_clock_us += 10;
    if (s_fail_short_write && count > 1) {
        return s_real_fwrite(data, size, count - 1, file);
    }
    return s_real_fwrite(data, size, count, file);
}

static void mbedtls_sha256_init(mbedtls_sha256_context *context) {
    assert(!s_lock && !hash_initialized);
    hash_initialized = true;
    context->bytes.clear();
    context->active = false;
}

static int mbedtls_sha256_starts(mbedtls_sha256_context *context, int is384) {
    if (is384 || fail_hash_start) return -1;
    context->bytes.clear();
    context->active = true;
    return 0;
}

static int mbedtls_sha256_update(mbedtls_sha256_context *context,
                                 const unsigned char *bytes, size_t length) {
    ++hash_calls;
    s_clock_us += 4;
    if (!context->active || s_fail_hash_update) return -1;
    context->bytes.insert(context->bytes.end(), bytes, bytes + length);
    return 0;
}

static void fake_digest(const uint8_t *bytes, size_t length, uint8_t digest[32]) {
    memset(digest, 0, 32);
    for (size_t i = 0; i < length; ++i) {
        const size_t slot = i % 32U;
        digest[slot] = static_cast<uint8_t>(digest[slot] * 33U ^ bytes[i]);
    }
}

static int mbedtls_sha256_finish(mbedtls_sha256_context *context,
                                 unsigned char digest[32]) {
    if (!context->active) return -1;
    fake_digest(context->bytes.data(), context->bytes.size(), digest);
    context->active = false;
    return 0;
}

static void mbedtls_sha256_free(mbedtls_sha256_context *context) {
    assert(!s_lock && hash_initialized);
    hash_initialized = false;
    context->bytes.clear();
    context->active = false;
}

static uint64_t now_us(void) { return ++s_clock_us; }

static bool sync_file(FILE *file) {
    ++s_sync_calls;
    s_clock_us += 30;
    return !s_fail_sync && fflush(file) == 0;
}


extern "C" bool commit_authority(
    const coffee_usb_ota_poc_record_t *record) {
    assert(!s_lock);
    if (record->state == COFFEE_USB_OTA_POC_READY) {
        assert(s_sync_calls && !s_usb_ota_poc_receive_file);
        assert(!s_usb_ota_poc_receive_hash.active);
    }
    ++s_persist_calls;
    return !s_fail_persist && coffee_usb_ota_poc_record_valid(record);
}

static void heap_caps_free(void *pointer) {
    assert(!s_lock);
    if (pointer == bounce) bounce = nullptr;
    free(pointer);
    ++s_free_calls;
}

static constexpr unsigned MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_DMA = 2,
    MALLOC_CAP_8BIT = 4, MALLOC_CAP_SPIRAM = 8;
static bool internal_available = true, psram_available = true;
static unsigned allocation_caps = 0, allocation_calls = 0;
static void *heap_caps_malloc(size_t length, unsigned caps) {
    if (length == kOtaDmaBufferBytes) {
        assert(!bounce && caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
    } else {
        assert(length == COFFEE_USB_OTA_POC_BLOCK_BYTES || length == 16384 || length == 65536);
    }
    allocation_caps = caps;
    ++allocation_calls;
    if ((caps & MALLOC_CAP_INTERNAL) && !internal_available) return nullptr;
    if ((caps & MALLOC_CAP_SPIRAM) && !psram_available) return nullptr;
    void *result = malloc(length);
    if (length == kOtaDmaBufferBytes) bounce = result;
    return result;
}

static coffee_usb_ota_poc_record_t current_slots() {
    coffee_usb_ota_poc_record_t copy;
    coffee_usb_ota_poc_lookup_t lookup;
    assert(coffee_data_plane_usb_ota_poc_status(&lookup, &copy));
    assert(lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT);
    return copy;
}

static unsigned slot_reads, diagnostic_reads, mounts, journal_reads;
static coffee_usb_ota_poc_record_t saved_authority;
static coffee_usb_ota_poc_lookup_t source;

extern "C" coffee_usb_ota_poc_lookup_t seed_slots(
        coffee_usb_ota_poc_record_t *record) {
    assert(!s_lock && ++slot_reads == mounts);
    if (source == COFFEE_USB_OTA_POC_LOOKUP_PRESENT) *record = saved_authority;
    return source;
}
extern "C" void seed_diagnostics(
        coffee_usb_ota_poc_diagnostics_t *out) {
    assert(!s_lock && ++diagnostic_reads == slot_reads);
    out->recovery_entry_us = 11;
    out->recovery_mount_us = 22;
    out->recovery_copy_us = 33;
    out->recovery_select_us = 44;
    out->main_health_us = 55;
    out->present_mask = 0x1f;
    out->recovery_profile.version = 1;
    out->recovery_profile.record_bytes = sizeof(out->recovery_profile);
    out->recovery_profile.padding = 0x12345678;  // Legacy alignment bytes.
    out->recovery_profile.valid = 1;
    out->recovery_profile.source_generation = 8;
    out->recovery_profile.source_slot = 1;
    out->recovery_profile.sd_read_us = 4;
}

static void mount_update(coffee_usb_ota_poc_lookup_t lookup) {
    source = lookup;
    ++mounts;
    const auto reads_before = journal_reads;
    StorageFiles files;
    memset(files.bytes, 0x5a, sizeof(files.bytes));
    const auto *error = coffee_update_mount(files.bytes);
    assert((error != nullptr) == (lookup == COFFEE_USB_OTA_POC_LOOKUP_ERROR ||
                                  lookup == COFFEE_USB_OTA_POC_LOOKUP_CORRUPT));
    assert(coffee_update_slots(nullptr) == lookup);
    assert(journal_reads == reads_before + (lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT ? 2 : 0));
    for (unsigned i = 0; i < 8; ++i) {
        coffee_usb_ota_poc_diagnostics_t snapshot = {};
        assert(coffee_data_plane_usb_ota_poc_diagnostics(&snapshot));
        assert(snapshot.recovery_entry_us == 11 && snapshot.recovery_mount_us == 22);
        assert(snapshot.recovery_copy_us == 33 && snapshot.recovery_select_us == 44);
        assert(snapshot.main_health_us == 55 && snapshot.present_mask == 0x1f);
        assert(snapshot.recovery_profile.valid == 1 && snapshot.recovery_profile.sd_read_us == 4);
        assert(snapshot.recovery_profile.source_generation == 8);
        assert(snapshot.recovery_profile.source_slot == 1);
    }
    assert(diagnostic_reads == mounts && slot_reads == mounts);
}

static void load_slots(const coffee_usb_ota_poc_record_t &value) {
    assert(coffee_usb_ota_poc_record_valid(&value));
    saved_authority = value;
    mount_update(COFFEE_USB_OTA_POC_LOOKUP_PRESENT);
}

// Forwarding is live before a telemetry queue subscribes.
extern "C" bool coffee_capture_send(const coffee_capture_record_t *, bool *, uint32_t *) {
    assert(!s_lock);
    return false;
}
static void uart_frame() {
    coffee_capture_record_t record = {};
    record.length = 1;
    coffee_data_plane_capture(&record);
}
#include "usb_slot_platform.hpp"
#define KV_STORAGE
#define KV_READER
#define KV_WRITER
#include "usb_nvs_host.h"

static FILE *open_slot(const char *path, const char *mode) {
    assert(!s_lock && !s_usb_ota_poc_receive_file);
    if (strstr(path, ".part") || strstr(path, ".candidate") || strstr(path, ".backup")) {
        assert(coffee_update_slots(nullptr) == COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
        s_usb_ota_poc_receive_file = fail_open ? nullptr : fopen(local_path(path), mode);
        return s_usb_ota_poc_receive_file;
    }
    assert(!strcmp(mode,"wb"));
    if (!strcmp(path, COFFEE_USB_OTA_POC_SLOT0_PATH)) {
        assert(coffee_update_slots(nullptr) == COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
    } else {
        // The alternate slot is unsafe to truncate until GOOD is durable.
        assert(s_persist_calls == 1 && !s_fail_persist);
        assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD);
        assert(!strcmp(path, COFFEE_USB_OTA_POC_SLOT1_PATH));
    }
    ++opened;
    if (fail_open) return nullptr;
    s_usb_ota_poc_receive_file = tmpfile();
    return s_usb_ota_poc_receive_file;
}

static int close_slot(FILE *file) {
    if (file == s_log_file) return fclose(file);
    assert(!s_lock && file == s_usb_ota_poc_receive_file);
    s_usb_ota_poc_receive_file = nullptr;
    const int result = fclose(file);
    return fail_close ? -1 : result;
}

static bool xQueueSend(void *, const OtaCommand *, unsigned);
static void vTaskDelay(int);

#define fopen open_slot
#define fclose close_slot
#define stat(p, out) stat(local_path(p), out)
#define mkdir(p, mode) mkdir(local_path(p), mode)
#define rename(p, dst) (reject_rename ? -1 : rename(local_path(p), local_path(dst)))
#include "usb_receiver.inc.hpp"
#undef stat
#undef mkdir
#undef rename
#undef fopen
#undef fclose

static const OtaCommand *ready_command;
extern "C" bool coffee_queue_take(OtaCommand *out) {
    assert(!s_lock);
    if (!ready_command) return false;
    *out = *ready_command;
    ready_command = nullptr;
    return true;
}
static void run_worker(const OtaCommand &command) {
    // A previous turn can leave unrelated bytes in the I/O workspace.
    static StorageFiles files;
    static bool started;
    if (!started) {
        coffee_test_update_init(files.update);
        started = true;
    }
    memset(files.bytes, 0x5a, sizeof(files.bytes));
    assert(!ready_command);
    ready_command = &command;
    assert(coffee_test_update_turn(files.update, mounted, files.bytes));
    assert(!ready_command && !coffee_test_update_turn(files.update, mounted, files.bytes));
    if (command.kind == kOtaCommandPocReceiveHttpStream) {
        s_http_job_id = command.job_id;
        coffee_data_job_t result;
        assert(coffee_job_read(command.job_id, &result));
        s_http_job_state = result.state;
    }
}

static bool xQueueSend(void *queue, const OtaCommand *command, unsigned) {
    assert(!s_lock && queue == s_ota_queue);
    if (refuse_send) return false;
    if (change_running_at_delivery) {
        const auto previous = s_image_state;
        s_image_state = ESP_OTA_IMG_PENDING_VERIFY;
        run_worker(*command);
        s_image_state = previous;
    } else if (delay_send) deferred = *command;
    else run_worker(*command);
    return true;
}

static void vTaskDelay(int ms) {
    if (!delay_send) {
        if (ms == 20) s_clock_us += 20000;
        return;
    }
    assert(!s_lock && !s_free_calls);
    if (delay_send && s_clock_us < 30000100) {
        s_clock_us += 31000000;
        return;
    }
    delay_send = false;
    // The in-flight write excludes even an abort after the deadline.
    assert(!coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
    run_worker(deferred);
}

static void remount_faults() {
    assert(coffee_usb_ota_poc_record_init(&saved_authority, 10, kGoodSha, kGoodRelease));
    source = COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
    StorageFiles files;
    const auto probe = [&](enum kv_fault fault, coffee_usb_ota_poc_lookup_t expected) {
        ++mounts;
        kv_fault = fault;
        const auto before = journal_reads;
        const auto *error = coffee_update_mount(files.bytes);
        assert(!kv.open && coffee_update_slots(nullptr) == expected);
        assert((error != nullptr) == (expected < 0));
        assert(journal_reads == before + (expected == COFFEE_USB_OTA_POC_LOOKUP_ABSENT ? 2 : 0));
        coffee_usb_ota_poc_diagnostics_t out = {};
        assert(coffee_data_plane_usb_ota_poc_diagnostics(&out));
        assert(out.recovery_profile.valid == (fault != KV_BAD_PROFILE));
        assert(out.recovery_profile.source_generation == (fault == KV_BAD_PROFILE ? 0 : 8));
        assert(out.present_mask == (fault == KV_MISSING_COUNTER ? 0x1b : 0x1f));
        assert(out.recovery_copy_us == (fault == KV_MISSING_COUNTER ? 0 : 33));
    };
    probe(KV_MISSING_KEY, COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
    probe(KV_MISSING_AFTER_SIZE, COFFEE_USB_OTA_POC_LOOKUP_ERROR);
    probe(KV_WRONG_LENGTH, COFFEE_USB_OTA_POC_LOOKUP_CORRUPT);
    probe(KV_PARTIAL, COFFEE_USB_OTA_POC_LOOKUP_CORRUPT);
    probe(KV_BAD_CRC, COFFEE_USB_OTA_POC_LOOKUP_CORRUPT);
    probe(KV_BAD_PROFILE, COFFEE_USB_OTA_POC_LOOKUP_PRESENT);
    probe(KV_MISSING_COUNTER, COFFEE_USB_OTA_POC_LOOKUP_PRESENT);
    probe(KV_OK, COFFEE_USB_OTA_POC_LOOKUP_PRESENT);
}

static void prepare() {
    assert(!s_usb_ota_poc_receive_file && !hash_initialized && !coffee_update_busy());
    coffee_usb_ota_poc_record_t initial;
    assert(coffee_usb_ota_poc_record_init(&initial, 10, kGoodSha, kGoodRelease));
    load_slots(initial);
    s_http_job_id = s_http_job_state = 0;
    s_sync_calls = s_write_calls = s_free_calls = s_persist_calls = 0;
    removed = hash_calls = opened = 0;
    fail_open = fail_close = fail_hash_start = false;
    s_fail_short_write = s_fail_hash_update = s_fail_sync = s_fail_persist = false;
    client_lease = client_offset = 0;
    client_block = nullptr;
    s_clock_us = 100;
}

static bool begin(uint32_t size, const char *digest, bool http = false) {
    uint8_t target = 0;
    uint32_t generation = 0;
    if (http)
        return coffee_data_plane_usb_ota_poc_http_receive_begin(true, size, digest, kCandidateRelease);
    if (!coffee_data_plane_usb_ota_poc_receive_begin(size, digest, kCandidateRelease,
            true, false, &client_block, &client_lease, &target, &generation))
        return false;
    assert(target == 1 && generation == 2 && client_block && client_lease);
    return true;
}

static void reset(uint32_t size, const char *digest, bool http = false) {
    prepare();
    assert(begin(size, digest, http));
    assert(opened == 1 && s_persist_calls == 1);
    s_persist_calls = 0;
}

static void write_chunk(const uint8_t *bytes, uint32_t length) {
    memcpy(client_block, bytes, length);
    uint32_t received = 0;
    assert(coffee_data_plane_usb_ota_poc_receive_write(client_lease, length, &received));
    client_offset += length;
    assert(received == client_offset && s_free_calls == 0);
}

static void write_full_image() {
    write_chunk(kImage, 16);
    write_chunk(kImage + 16, 4);
}

static uint32_t stream_http_body(const char *transaction_id, uint32_t offset,
                                 uint32_t body_bytes, const uint8_t *prefix,
                                 uint16_t prefix_bytes, const uint8_t *tail,
                                 size_t tail_bytes, bool journal = false) {
    int sockets[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    std::thread sender([&]() {
        size_t sent = 0;
        while (sent < tail_bytes) {
            const ssize_t count = send(sockets[1], tail + sent,
                                       tail_bytes - sent, 0);
            assert(count > 0);
            sent += static_cast<size_t>(count);
        }
        shutdown(sockets[1], SHUT_WR);
    });
    const uint32_t job_id = journal ? coffee_data_plane_ota_upload_stream(
        transaction_id, offset, sockets[0], prefix, prefix_bytes, body_bytes) :
        coffee_data_plane_usb_ota_poc_http_receive_stream(
        transaction_id, offset, sockets[0], prefix, prefix_bytes, body_bytes);
    sender.join();
    close(sockets[0]);
    close(sockets[1]);
    return job_id;
}

static unsigned state(uint32_t job) {
    coffee_data_job_t result;
    assert(job && coffee_job_read(job,&result));
    return result.state;
}

static void provision() {
    prepare();
    main_image.resize(65536 + 23);
    for (size_t i = 0; i < main_image.size(); ++i)
        main_image[i] = static_cast<uint8_t>(i % 251U);
    uint8_t digest[32];
    fake_digest(main_image.data(), main_image.size(), digest);
    char sha[65] = {};
    for (size_t i = 0; i < 32; ++i) snprintf(sha + 2 * i, 3, "%02x", digest[i]);
    mount_update(COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
    const auto request = [&](const char *id) {
        return coffee_data_plane_usb_ota_poc_provision(true, main_image.size(), sha, id);
    };
    assert(!coffee_data_plane_usb_ota_poc_provision(false, main_image.size(), sha, kGoodRelease));
    assert(!request("0200000000a1-11290"));
    assert(state(request(kCandidateRelease)) == 3);
    s_running = &kOta1;
    assert(state(request(kGoodRelease)) == 3);
    s_running = &kOta0;
    s_image_state = ESP_OTA_IMG_PENDING_VERIFY;
    assert(state(request(kGoodRelease)) == 3);
    assert(!opened && !reads && !s_persist_calls);
    s_image_state = ESP_OTA_IMG_VALID;
    s_fail_sync = true;
    assert(state(request(kGoodRelease)) == 3);
    assert(!s_persist_calls && s_free_calls == 1 && !s_usb_ota_poc_receive_file);
    s_fail_sync = false;
    assert(state(request(kGoodRelease)) == 2);
    assert(reads == 10 && samples == 2 && s_sync_calls == 2 && s_free_calls == 2);
    assert(s_persist_calls == 1 && current_slots().good_slot == 0);
    assert(!strcmp(current_slots().slots[0].sha256, sha));
    assert(state(request(kGoodRelease)) == 2);
    assert(state(request(kCandidateRelease)) == 3);
    assert(s_persist_calls == 1 && reads == 10);
}

static void activate(const coffee_usb_ota_poc_record_t &record) {
    const auto request = [] {return coffee_data_plane_usb_ota_poc_activate(true);};
    assert(!coffee_data_plane_usb_ota_poc_activate(false));
    const auto &slot=record.slots[1];
    assert(!coffee_data_plane_usb_ota_poc_activate_expected(true, record.generation+1,
        1, slot.size_bytes, slot.sha256, slot.release_id));
    delay_send = true;
    const uint32_t queued = request();
    assert(queued && !request());
    delay_send = false;
    auto newer = record;
    ++newer.generation;
    coffee_usb_ota_poc_seal(&newer);
    load_slots(newer);
    run_worker(deferred);
    assert(state(queued) == 3 && !selections);
    load_slots(record);
    coffee_release_payload_id = kCandidateRelease;
    assert(state(request()) == 3 && !selections);
    coffee_release_payload_id = kGoodRelease;
    reject_selection = true;
    assert(state(request()) == 3 && selections == 1 && !restarts);
    reject_selection = false;
    assert(state(request()) == 2 && selections == 2 && restarts == 1);
    const auto after = current_slots();
    assert(!memcmp(&record, &after, sizeof(record)));
}

static void confirm(coffee_usb_ota_poc_record_t ready) {
    assert(coffee_usb_ota_poc_prepare_activation(&ready));
    const auto request = [](const char *id) {
        return state(coffee_data_plane_ota_confirm_boot(id));
    };
    coffee_release_payload_id = kCandidateRelease;
    mount_update(COFFEE_USB_OTA_POC_LOOKUP_CORRUPT);
    assert(request(kCandidateRelease) == 3);
    load_slots(ready);
    s_persist_calls = 0;
    assert(request(kCandidateRelease) == 3);  // VALID cannot promote.
    s_image_state = ESP_OTA_IMG_PENDING_VERIFY;
    s_running = &kOta1;
    assert(request(kCandidateRelease) == 3);
    s_running = &kOta0;
    assert(request(kGoodRelease) == 3);
    assert(!marks && !health_updates && !s_persist_calls);
    kv_fault = KV_SET_FAILED;
    assert(request(kCandidateRelease) == 3 && !s_persist_calls && !marks && !kv.open);
    assert(current_slots().generation == ready.generation);
    kv_fault = KV_OK;
    s_fail_persist = true;
    assert(request(kCandidateRelease) == 3 && !marks && !health_updates);
    assert(current_slots().generation == ready.generation);
    s_fail_persist = false;
    reject_mark = true;
    assert(request(kCandidateRelease) == 3 && marks == 1 && health_updates == 1);
    const auto committed = current_slots();
    assert(committed.generation == ready.generation + 1 && committed.good_slot == 1);
    reject_mark = false;
    assert(request(kCandidateRelease) == 2 && marks == 2 && health_updates == 2);
    assert(request(kCandidateRelease) == 2 && marks == 2 && health_updates == 3);
    assert(current_slots().generation == committed.generation && s_persist_calls == 2);

    coffee_release_payload_id = kGoodRelease;
    ready.state = COFFEE_USB_OTA_POC_ROLLBACK;
    coffee_usb_ota_poc_seal(&ready);
    load_slots(ready);
    assert(request(kGoodRelease) == 2 && marks == 2 && health_updates == 4);
    const auto restored = current_slots();
    assert(restored.state == COFFEE_USB_OTA_POC_GOOD && !restored.good_slot);
    assert(!restored.slots[1].size_bytes && s_persist_calls == 3);
}

static void test_activation(const std::string &base, size_t candidate_bytes) {
    const auto backup = base + ".backup", temp = backup + ".tmp";
    const auto request = [] {
        s_clock_us += 31000000;
        return state(coffee_data_plane_ota_activate(kGoodSha, true));
    };
    const auto read = [] {
        coffee_ota_journal_slots_t slots;
        coffee_ota_journal_load_result_t diag;
        assert(coffee_ota_journal_load_detailed("coffee-ota/journal.0", "coffee-ota/journal.1",
                                                &slots, &diag));
        return slots.slots[diag.selected_slot];
    };
    coffee_release_payload_id = kGoodRelease;
    s_image_state = ESP_OTA_IMG_VALID;
    s_running = &kOta0;
    selections = restarts = reads = marks = 0;
    reject_mark = reject_selection = false;
    main_image.resize(4 * 65536 + 77, 42);
    uart_frame();
    assert(!coffee_data_plane_ota_activate(kGoodSha, true));
    assert(!coffee_data_plane_ota_activate(kGoodSha, false));
    s_log_file = tmpfile();
    assert(s_log_file);
    interrupt_copy = true;
    assert(request() == 3 && !log_paused && reads == 1 && !selections);
    assert(!journal_writes && access(temp.c_str(), F_OK) != 0);
    for (unsigned fail = 0; fail < 4; ++fail) {
        s_fail_short_write = fail == 0;
        s_fail_sync = fail == 1;
        fail_close = fail == 2;
        reject_rename = fail == 3;
        assert(request() == 3 && !selections && !journal_writes);
        assert(access(backup.c_str(), F_OK) != 0 && access(temp.c_str(), F_OK) != 0);
        assert(!s_usb_ota_poc_receive_file && !hash_initialized && !bounce);
    }
    reject_rename = false;
    internal_available = false;
    reads = 0;
    reject_selection = true;
    assert(request() == 3 && reads == 5 && selections == 1 && !restarts);
    assert(journal_writes == 1 && !log_paused);
    const auto saved = read();
    assert(saved.phase == COFFEE_OTA_PHASE_BACKUP_VERIFIED && saved.generation == 2);
    assert(saved.backup_bytes == main_image.size() && saved.candidate_bytes == candidate_bytes);
    assert(!strcmp(saved.previous_release_id, kGoodRelease));
    FILE *file = fopen(backup.c_str(), "rb");
    std::vector<uint8_t> bytes(main_image.size());
    assert(file && fread(bytes.data(), 1, bytes.size(), file) == bytes.size());
    assert(!fclose(file) && bytes == main_image);
    reject_selection = false;
    assert(request() == 2 && selections == 2 && restarts == 1);
    assert(journal_writes == 1 && reads == 5);
    // Recovery would normally make this selection on its own stack.
    auto selected = saved;
    ++selected.generation;
    selected.phase = COFFEE_OTA_PHASE_MAIN_SELECTED;
    coffee_ota_record_seal(&selected);
    assert(coffee_ota_journal_write("coffee-ota/journal.0", &selected));
    assert(!unlink(backup.c_str()));
    coffee_update_reset();
    // An intact older SD journal cannot stand in for unreadable NVS.
    for (auto lookup : {COFFEE_USB_OTA_POC_LOOKUP_ERROR, COFFEE_USB_OTA_POC_LOOKUP_CORRUPT}) {
        mount_update(lookup);
        coffee_ota_upload_status_t status;
        assert(!coffee_data_plane_ota_status(kGoodSha, &status));
        assert(!coffee_data_plane_ota_activate(kGoodSha, true));
    }
    mount_update(COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
    coffee_ota_upload_status_t loaded;
    assert(coffee_data_plane_ota_status(kGoodSha, &loaded));
    assert(loaded.journal_generation == selected.generation);
    assert(!strcmp(loaded.release_id, kCandidateRelease));
    assert(!strcmp(loaded.previous_release_id, kGoodRelease));
    s_image_state = ESP_OTA_IMG_PENDING_VERIFY;
    coffee_release_payload_id = kCandidateRelease;
    const auto confirm = [] { return state(coffee_data_plane_ota_confirm_boot(kCandidateRelease)); };
    reject_write = true;
    assert(confirm() == 3 && !marks && read().generation == selected.generation);
    reject_write = false;
    reject_mark = true;
    assert(confirm() == 3 && marks == 1 && read().phase == COFFEE_OTA_PHASE_MAIN_CONFIRMING);
    reject_mark = false;
    assert(confirm() == 2 && marks == 2 && read().phase == COFFEE_OTA_PHASE_MAIN_CONFIRMED);
    assert(read().generation == selected.generation + 2 && journal_writes == 3);
    assert(confirm() == 2 && marks == 2 && journal_writes == 3);
}

static void test_journal_upload() {
    const std::string base = std::string("coffee-ota/") + kGoodSha;
    const auto candidate = base + ".candidate", partial = base + ".part";
    const auto status = []() {
        coffee_ota_upload_status_t result;
        assert(coffee_data_plane_ota_status(kGoodSha, &result));
        return result;
    };
    const auto init = []() {
        assert(!s_usb_ota_poc_receive_file && !hash_initialized && !bounce);
        coffee_update_reset();
        mount_update(COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
        stage_writes.clear();
        s_sync_calls = allocation_calls = s_free_calls = 0;
        internal_available = mounted = true;
        fail_close = reject_rename = fail_open = fail_hash_start = false;
        s_fail_short_write = s_fail_sync = s_fail_hash_update = false;
    };
    std::vector<uint8_t> image;
    char sha[65] = {};
    auto prepare_image = [&](size_t n) {
        init();
        image.assign(n, 42);
        // Straddle the 64 KiB socket block, and on short uploads the HTTP prefix.
        const std::string label = std::string("COFFEE_RELEASE_ID:") + kCandidateRelease;
        memcpy(image.data() + (n > 65536 + label.size() ? 65536 - 7 : 1),
               label.data(), label.size());
        uint8_t digest[32];
        fake_digest(image.data(), n, digest);
        for (size_t i = 0; i < 32; ++i) snprintf(sha + 2 * i, 3, "%02x", digest[i]);
    };
    auto start = [&](const char *id = kCandidateRelease) {
        return coffee_data_plane_ota_upload_begin(kGoodSha, image.size(), sha, id);
    };
    auto send = [&](size_t offset, size_t count, size_t missing = 0) {
        const auto *bytes = image.data() + offset;
        return state(stream_http_body(kGoodSha, offset, count, bytes, 3, bytes + 3,
                                      count - 3 - missing, true));
    };
    const auto complete = []() {
        return state(coffee_data_plane_ota_upload_complete(kGoodSha));
    };
    const auto restore = [&](size_t n, const char *digest, const char *release,
                             const char *error = nullptr) {
        const auto job = coffee_data_plane_ota_candidate_restore(kGoodSha, n, digest, release);
        coffee_data_job_t result;
        assert(job && coffee_job_read(job, &result));
        assert(!hash_initialized && !s_usb_ota_poc_receive_file && !bounce);
        if (!error) {
            assert(result.state == 2 && status().state == kOtaStaged);
            assert(status().received_bytes == n && !strcmp(status().release_id, release));
            return;
        }
        assert(result.state == 3 && !strcmp(result.error, error));
        coffee_ota_upload_status_t old;
        assert(coffee_data_plane_ota_status(kGoodRelease, &old));
        assert(old.size_bytes == 128 && old.state == kOtaStaged);
    };
    const auto previous = []() {
        coffee_ota_record_t record;
        assert(coffee_ota_record_init(&record, kGoodRelease, kGoodRelease,
                                     kCandidateRelease, 128, kGoodSha));
        coffee_update_journal(&record, true);
    };
    prepare_image(512);
    previous();
    mounted = false;
    restore(512, sha, kCandidateRelease, "storage_unavailable");
    mounted = true;
    restore(512, sha, kCandidateRelease, "candidate_missing");
    for (unsigned pass = 0; pass < 3; ++pass) {
        const size_t n = pass == 1 ? 65536 + 13 : 1024 * 1024;
        prepare_image(n);
        internal_available = pass != 2;
        const auto job = start();
        assert(state(job) == 2 && start() == job);
        assert(!coffee_data_plane_ota_confirm_boot(kGoodRelease));
        previous();  // A mount retry can still see the preceding journal.
        assert(status().state == kOtaReceiving && status().size_bytes == n);
        assert(!coffee_data_plane_ota_upload_complete(kGoodSha));
        assert(send(0, n) == 2 && !bounce && allocation_calls == 1);
        assert(s_free_calls == (pass == 2 ? 0U : 1U) && s_sync_calls == 1);
        assert(status().received_bytes == n && status().write_batches == (pass == 1 ? 2 : 16));
        const size_t step = pass == 2 ? 65536 : 4096;
        assert(stage_writes.size() == (n + step - 1) / step);
        for (size_t i = 0; i < stage_writes.size(); ++i)
            assert(stage_writes[i] == std::min(step, n - i * step));
        assert(complete() == 2 && status().state == kOtaStaged);
        assert(access(partial.c_str(), F_OK) != 0 && !hash_initialized);
        FILE *file = fopen(candidate.c_str(), "rb");
        std::vector<uint8_t> bytes(n);
        assert(file && fread(bytes.data(), 1, n, file) == n && bytes == image);
        assert(fgetc(file) == EOF && !fclose(file));
        init();
        assert(state(start()) == 2 && status().state == kOtaStaged);
        init();
        previous();
        restore(n - 1, sha, kCandidateRelease, "candidate_size_mismatch");
        fail_open = true;
        restore(n, sha, kCandidateRelease, "candidate_hash_unavailable");
        fail_open = false;
        restore(n, kGoodSha, kCandidateRelease, "candidate_hash_mismatch");
        restore(n, sha, kGoodRelease, "candidate_release_mismatch");
        internal_available = pass != 2;
        restore(n, sha, kCandidateRelease);
        assert(!s_sync_calls && stage_writes.empty() && access(candidate.c_str(), F_OK) == 0);
        init();
        sha[0] = sha[0] == '0' ? '1' : '0';
        assert(state(start()) == 3 && status().state == kOtaFailed);
        if (pass == 2) {
            prepare_image(n);
            restore(n, sha, kCandidateRelease);
            test_activation(base, n);
        }
        assert(!unlink(candidate.c_str()));
    }
    prepare_image(512);
    fail_hash_start = true;
    assert(state(start()) == 3 && access(partial.c_str(), F_OK) != 0);
    for (unsigned failure = 0; failure < 9; ++failure) {
        prepare_image(512);
        assert(state(start(failure == 6 ? kGoodRelease : kCandidateRelease)) == 2);
        assert(send(0, 256) == 2 && status().received_bytes == 256);
        s_fail_sync = failure == 0;
        s_fail_short_write = failure == 1;
        s_fail_hash_update = failure == 2;
        mounted = failure != 3;
        if (failure == 5) image[400] ^= 1;
        const auto result = send(256, 256, failure == 4 ? 1 : 0);
        if (failure < 5) {
            assert(result == 3 && status().received_bytes == 256);
            assert(s_sync_calls == (failure == 0 ? 2U : 1U));
        } else {
            assert(result == 2 && status().received_bytes == 512);
            fail_close = failure == 7;
            reject_rename = failure == 8;
            assert(complete() == 3);
        }
        assert(status().state == kOtaFailed && !coffee_update_streaming());
        assert(access(candidate.c_str(), F_OK) != 0 && !s_usb_ota_poc_receive_file);
        assert(!hash_initialized && !bounce);
    }
    init();
    previous();
    restore(512, sha, kCandidateRelease, "partial_after_reset");
    assert(access(partial.c_str(), F_OK) == 0);
    // A file can match the supplied digest without any embedded marker.
    std::vector<uint8_t> invalid(4096, 42);
    FILE *bad = fopen(candidate.c_str(), "wb");
    assert(bad && fwrite(invalid.data(), 1, invalid.size(), bad) == invalid.size());
    assert(!fclose(bad));
    uint8_t digest[32];
    fake_digest(invalid.data(), invalid.size(), digest);
    for (size_t i = 0; i < 32; ++i) snprintf(sha + 2 * i, 3, "%02x", digest[i]);
    restore(invalid.size(), sha, kCandidateRelease, "candidate_release_unavailable");
    assert(!unlink(candidate.c_str()) && !unlink(partial.c_str()));
}

#include "usb_wire_host.hpp"

int main() {
    uint8_t digest[32];
    char expected_sha[65];
    static const char hex[] = "0123456789abcdef";
    fake_digest(kImage, sizeof(kImage), digest);
    for (size_t i = 0; i < sizeof(digest); ++i) {
        expected_sha[2 * i] = hex[digest[i] >> 4];
        expected_sha[2 * i + 1] = hex[digest[i] & 0x0f];
    }
    expected_sha[64] = '\0';

    psram_available = true;
    provision();
    remount_faults();
    test_wire();
    // A real board had only 43--67 bytes of DMA memory left. Go through
    // the public producer and preserve internal RAM with either heap state.
    for (bool available : {true, false}) {
        prepare();
        internal_available = available;
        allocation_calls = 0;
        assert(begin(sizeof(kImage), expected_sha));
        assert(allocation_calls == 1 && allocation_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        assert(coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
        assert(s_free_calls == 1);
    }
    prepare();
    internal_available = true;
    psram_available = false;
    allocation_calls = 0;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(allocation_calls == 1 && allocation_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(!opened && !s_free_calls && !client_lease && !client_block);
    psram_available = true;
    prepare();
    refuse_send = true;
    allocation_calls = 0;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(!opened && !allocation_calls && !s_free_calls && !client_lease && !client_block);
    refuse_send = false;
    change_running_at_delivery = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(!opened && !allocation_calls && !s_persist_calls && !client_lease && !client_block);
    assert(!coffee_update_busy());
    change_running_at_delivery = false;
    s_fail_persist = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(!opened && s_free_calls == 1 && !removed);
    prepare();
    fail_open = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(opened == 1 && s_free_calls == 1 && removed == 1);
    prepare();
    fail_hash_start = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(opened == 1 && s_free_calls == 1 && removed == 1);
    assert(!hash_initialized && !s_usb_ota_poc_receive_file);

    // A late open never lends the sender a block. USB retains a lease
    // for explicit cancellation. HTTP has no lease output and cancels here.
    prepare();
    delay_send = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(client_lease && !client_block && !s_free_calls);
    assert(coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
    assert(s_free_calls == 1 && !coffee_update_busy());
    prepare();
    delay_send = true;
    assert(!begin(sizeof(kImage), expected_sha, true));
    assert(s_free_calls == 1 && !coffee_update_busy() && !s_usb_ota_poc_receive_file);
    reset(sizeof(kImage), expected_sha);
    delay_send = true;
    memcpy(client_block, kImage, 16);
    uint32_t ack = 0;
    assert(!coffee_data_plane_usb_ota_poc_receive_write(client_lease, 16, &ack));
    assert(!delay_send && s_write_calls == 1 && !s_free_calls && !ack);
    assert(coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
    assert(s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    refuse_send = true;
    assert(!coffee_data_plane_usb_ota_poc_receive_write(client_lease, 16, &ack));
    assert(!s_free_calls && !s_write_calls);
    refuse_send = false;
    // A refused write has not surrendered the caller's block. A second
    // client cannot retire it, and the original writer can still finish.
    assert(!begin(sizeof(kImage), expected_sha, true));
    assert(!s_free_calls && s_usb_ota_poc_receive_file);
    const uint8_t stale_bytes[] = {99, 100};
    memcpy(client_block, stale_bytes, sizeof(stale_bytes));
    uint32_t stale_received = 0;
    assert(!coffee_data_plane_usb_ota_poc_receive_write(
        client_lease + 1, sizeof(stale_bytes),
        &stale_received));
    assert(stale_received == 0 && s_write_calls == 0 &&
           s_free_calls == 0);
    write_full_image();
    assert(s_sync_calls == 0 && s_free_calls == 0);
    coffee_usb_ota_poc_receive_stats_t stats = {};
    coffee_usb_ota_poc_record_t finished_record = {};
    const uint32_t completed_lease = client_lease;
    assert(coffee_data_plane_usb_ota_poc_receive_finish(
        completed_lease, &stats, &finished_record));
    assert(finished_record.state == COFFEE_USB_OTA_POC_READY);
    assert(stats.bytes_received == sizeof(kImage));
    assert(stats.block_bytes == COFFEE_USB_OTA_POC_BLOCK_BYTES);
    assert(stats.slot == 1);
    assert(stats.generation == finished_record.generation);
    assert(stats.generation > 0);
    assert(!coffee_update_busy() && s_free_calls == 1 && !removed);
    assert(!coffee_data_plane_usb_ota_poc_receive_abort(completed_lease));
    assert(current_slots().state == COFFEE_USB_OTA_POC_READY);
    assert(s_sync_calls == 1 && s_persist_calls == 1 && s_free_calls == 1);
    assert(stats.write_total_us > 0);
    assert(stats.fwrite_us > 0);
    assert(stats.sha_update_us > 0);
    assert(stats.storage_wait_us > 0);
    assert(stats.finish_us > 0);
    assert(stats.sync_us > 0);
    activate(finished_record);
    confirm(finished_record);

    reset(sizeof(kImage), expected_sha);
    s_fail_short_write = true;
    uint32_t received = 0;
    memcpy(client_block, kImage, 16);
    assert(!coffee_data_plane_usb_ota_poc_receive_write(
        client_lease, 16, &received));
    assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD &&
           !s_free_calls && !hash_calls);
    assert(!coffee_data_plane_usb_ota_poc_receive_write(client_lease, 16, &received));
    assert(s_write_calls == 1);
    assert(coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
    assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_chunk(kImage, 16);
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 0 && s_free_calls == 0);
    assert(coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
    assert(s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    s_fail_hash_update = true;
    memcpy(client_block, kImage, 16);
    assert(!coffee_data_plane_usb_ota_poc_receive_write(client_lease, 16, &ack));
    assert(s_write_calls == 1 && hash_calls == 1 && !ack);
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
    assert(s_free_calls == 1 && !s_sync_calls);

    char wrong_sha[65];
    memcpy(wrong_sha, expected_sha, sizeof(wrong_sha));
    wrong_sha[0] = wrong_sha[0] == '0' ? '1' : '0';
    reset(sizeof(kImage), wrong_sha);
    write_full_image();
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_full_image();
    fail_close = true;
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(s_sync_calls == 1 && !s_persist_calls && s_free_calls == 1 && removed == 1);

    reset(sizeof(kImage), expected_sha);
    write_full_image();
    s_fail_sync = true;
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_full_image();
    s_fail_persist = true;
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 1 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha, true);
    const uint32_t http_job = stream_http_body(expected_sha, 0,
        sizeof(kImage), kImage, 5, kImage + 5, sizeof(kImage) - 5);
    assert(http_job == s_http_job_id && s_http_job_state == 2);
    assert(s_sync_calls == 1 && s_free_calls == 0);
    coffee_ota_upload_status_t upload_status = {};
    assert(coffee_data_plane_ota_status("short", &upload_status));
    assert(upload_status.backend == COFFEE_OTA_BACKEND_DUAL_SLOT && upload_status.state == kOtaIdle);
    assert(coffee_data_plane_ota_status(nullptr, &upload_status));
    assert(upload_status.state == kOtaReceiving && !strcmp(upload_status.transaction_id, expected_sha));
    assert(coffee_data_plane_ota_status(expected_sha, &upload_status));
    assert(upload_status.backend == COFFEE_OTA_BACKEND_DUAL_SLOT &&
           upload_status.state == kOtaReceiving &&
           upload_status.received_bytes == sizeof(kImage) &&
           upload_status.generation == current_slots().generation &&
           upload_status.slot == 1);
    uint32_t usb_ack = 0;
    assert(!coffee_data_plane_usb_ota_poc_receive_write(
        client_lease, 1, &usb_ack));
    assert(coffee_data_plane_usb_ota_poc_http_receive_complete(expected_sha));
    assert(current_slots().state == COFFEE_USB_OTA_POC_READY &&
           current_slots().generation == 3 && s_sync_calls == 2 &&
           s_free_calls == 1);
    assert(strcmp(current_slots().slots[1].sha256, expected_sha) == 0);
    assert(coffee_data_plane_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaStaged &&
           upload_status.generation == current_slots().generation &&
           upload_status.slot == 1);

    // One network block exceeds the live DMA staging buffer. Splitting must
    // preserve all bytes and hash input, with one sync for the HTTP request.
    std::vector<uint8_t> large_body(COFFEE_NETWORK_BLOCK_BYTES + 17U);
    for (size_t i = 0; i < large_body.size(); ++i)
        large_body[i] = static_cast<uint8_t>(i % 251U);
    reset(static_cast<uint32_t>(large_body.size()), expected_sha, true);
    assert(stream_http_body(expected_sha, 0,
        static_cast<uint32_t>(large_body.size()), large_body.data(), 512,
        large_body.data() + 512, large_body.size() - 512) != 0);
    assert(s_http_job_state == 2);
    assert(coffee_data_plane_ota_status(expected_sha, &upload_status));
    assert(upload_status.received_bytes == large_body.size());
    assert(s_sync_calls == 1);
    assert(s_write_calls >= (large_body.size() +
        COFFEE_USB_OTA_POC_BLOCK_BYTES - 1) / COFFEE_USB_OTA_POC_BLOCK_BYTES);
    assert(s_usb_ota_poc_receive_hash.bytes == large_body);
    std::vector<uint8_t> stored_body(large_body.size());
    rewind(s_usb_ota_poc_receive_file);
    assert(fread(stored_body.data(), 1, stored_body.size(),
                 s_usb_ota_poc_receive_file) == stored_body.size());
    assert(stored_body == large_body);
    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));

    // Disconnect after one full block and a partial block, then resume from
    // the synced offset. Both file bytes and hash input must stay exact.
    large_body.resize(COFFEE_NETWORK_BLOCK_BYTES * 2U + 17U);
    for (size_t i = 0; i < large_body.size(); ++i)
        large_body[i] = static_cast<uint8_t>(i % 251U);
    uint8_t resume_digest[32];
    char resume_sha[65] = {};
    fake_digest(large_body.data(), large_body.size(), resume_digest);
    for (size_t i = 0; i < 32; ++i) {
        resume_sha[2 * i] = hex[resume_digest[i] >> 4];
        resume_sha[2 * i + 1] = hex[resume_digest[i] & 15];
    }
    reset(static_cast<uint32_t>(large_body.size()), resume_sha, true);
    assert(stream_http_body(resume_sha, 0, large_body.size(),
        nullptr, 0, large_body.data(), COFFEE_NETWORK_BLOCK_BYTES + 9U) != 0);
    assert(s_http_job_state == 3);
    assert(s_sync_calls == 1 && s_free_calls == 0);
    assert(coffee_data_plane_ota_status(resume_sha, &upload_status));
    assert(upload_status.state == kOtaReceiving &&
           upload_status.received_bytes == COFFEE_NETWORK_BLOCK_BYTES);
    const uint32_t resume = upload_status.received_bytes;
    assert(stream_http_body(resume_sha, resume, large_body.size() - resume,
        nullptr, 0, large_body.data() + resume, large_body.size() - resume) != 0);
    assert(s_http_job_state == 2 && s_sync_calls == 2);
    assert(s_usb_ota_poc_receive_hash.bytes == large_body);
    stored_body.resize(large_body.size());
    rewind(s_usb_ota_poc_receive_file);
    assert(fread(stored_body.data(), 1, stored_body.size(),
                 s_usb_ota_poc_receive_file) == stored_body.size());
    assert(stored_body == large_body);
    assert(coffee_data_plane_usb_ota_poc_http_receive_complete(resume_sha));
    assert(current_slots().state == COFFEE_USB_OTA_POC_READY);

    reset(sizeof(kImage), expected_sha, true);
    const uint32_t short_http_job = stream_http_body(expected_sha, 0,
        sizeof(kImage), kImage, 5, kImage + 5, 7);
    assert(short_http_job == s_http_job_id && s_http_job_state == 3);
    assert(coffee_data_plane_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaReceiving &&
           upload_status.received_bytes == 0 && s_sync_calls == 0 &&
           current_slots().state == COFFEE_USB_OTA_POC_GOOD);
    assert(!coffee_data_plane_usb_ota_poc_http_receive_complete(expected_sha));
    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));
    assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD &&
           s_free_calls == 1 && s_sync_calls == 0);
    assert(coffee_data_plane_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaIdle &&
           upload_status.transaction_id[0] == '\0');

    reset(sizeof(kImage), expected_sha, true);
    assert(stream_http_body(expected_sha, 0, sizeof(kImage), kImage, 5,
        kImage + 5, sizeof(kImage) - 5) != 0);
    const uint32_t writes_before_stale = s_write_calls;
    int stale_sockets[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, stale_sockets) == 0);
    uint8_t stale_prefix = 0;
    assert(coffee_data_plane_usb_ota_poc_http_receive_stream(
        expected_sha, 0, stale_sockets[0], &stale_prefix, 1, 1) == 0);
    assert(s_write_calls == writes_before_stale && !coffee_update_streaming());
    close(stale_sockets[0]);
    close(stale_sockets[1]);

    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));
    // A failed sync cannot publish bytes to a reconnecting sender.
    reset(sizeof(kImage), expected_sha, true);
    s_fail_sync = true;
    assert(stream_http_body(expected_sha, 0, sizeof(kImage), kImage, 5,
        kImage + 5, sizeof(kImage) - 5) != 0);
    assert(s_http_job_state == 3 && s_sync_calls == 1);
    assert(coffee_data_plane_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaFailed && !upload_status.received_bytes);
    assert(!coffee_data_plane_usb_ota_poc_http_receive_complete(expected_sha));
    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));
    assert(s_free_calls == 1 && !coffee_update_busy());

    // A full default-batch reinstall left both slots holding the same image;
    // querying that image must report the confirmed slot, not a failed backup.
    auto duplicate = current_slots();
    duplicate.slots[1] = duplicate.slots[0];
    for (uint8_t good = 0; good < 2; ++good) {
        duplicate.good_slot = good;
        duplicate.state = COFFEE_USB_OTA_POC_GOOD;
        coffee_usb_ota_poc_seal(&duplicate);
        load_slots(duplicate);
        assert(coffee_data_plane_ota_status(kGoodSha, &upload_status));
        assert(upload_status.state == kOtaConfirmed && upload_status.slot == good);

        duplicate.state = COFFEE_USB_OTA_POC_READY;
        coffee_usb_ota_poc_seal(&duplicate);
        load_slots(duplicate);
        assert(coffee_data_plane_ota_status(kGoodSha, &upload_status));
        assert(upload_status.state == kOtaStaged && upload_status.slot == (good ^ 1U));
    }

    test_journal_upload();
    std::puts("USB POC production writer/finalizer ownership witnesses passed");
    return 0;
}
