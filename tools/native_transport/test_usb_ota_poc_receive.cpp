// Production-extracted USB POC storage owner commands with fake IDF/file I/O.
#include "usb_ota_poc.h"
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
#include <thread>
#include <unistd.h>
#include <vector>

static uint32_t removed;
static int ignore_remove(const char *path) {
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
static constexpr uint32_t kOtaHttpBatchMaxBytes = 1024U * 1024U;
static coffee_usb_ota_poc_record_t s_usb_ota_poc_record = {};
static coffee_usb_ota_poc_record_t s_usb_ota_poc_status_record = {};
static coffee_usb_ota_poc_lookup_t s_usb_ota_poc_status_lookup =
    COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
static coffee_usb_ota_poc_lookup_t s_usb_ota_poc_lookup =
    COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
static uint8_t *client_block;
static uint32_t client_lease, client_offset;
static FILE *s_ota_upload_file = nullptr;
static FILE *s_usb_ota_poc_receive_file = nullptr;
static mbedtls_sha256_context s_usb_ota_poc_receive_hash = {};
static int s_lock = 0;
static bool refuse_send, delay_send;
static OtaCommand deferred;
static void *s_ota_queue = &deferred;
static uint32_t opened, hash_calls;
static uint32_t s_http_job_id = 0;
static uint8_t s_http_job_state = 0;
static uint8_t s_ota_batch_buffer[512] = {};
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

static void storage_set_operation(const char *, bool) {}

extern "C" bool coffee_usb_ota_poc_nvs_persist(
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
    free(pointer);
    ++s_free_calls;
}

static constexpr unsigned MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_DMA = 2,
    MALLOC_CAP_8BIT = 4, MALLOC_CAP_SPIRAM = 8;
static bool internal_available = true, psram_available = true;
static unsigned allocation_caps = 0, allocation_calls = 0;
static void *heap_caps_malloc(size_t length, unsigned caps) {
    assert(length == COFFEE_USB_OTA_POC_BLOCK_BYTES || length == 16384);
    allocation_caps = caps;
    ++allocation_calls;
    if ((caps & MALLOC_CAP_INTERNAL) && !internal_available) return nullptr;
    if ((caps & MALLOC_CAP_SPIRAM) && !psram_available) return nullptr;
    return malloc(length);
}

#include "usb_slot_platform.hpp"

static FILE *open_slot(const char *path, const char *mode) {
    assert(!s_lock && !strcmp(mode,"wb"));
    if (!strcmp(path, COFFEE_USB_OTA_POC_SLOT0_PATH)) {
        assert(s_usb_ota_poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
    } else {
        // The alternate slot is unsafe to truncate until GOOD is durable.
        assert(s_persist_calls == 1 && !s_fail_persist);
        assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD);
        assert(!strcmp(path, COFFEE_USB_OTA_POC_SLOT1_PATH));
    }
    ++opened;
    if (fail_open) return nullptr;
    s_usb_ota_poc_receive_file = tmpfile();
    return s_usb_ota_poc_receive_file;
}

static int close_slot(FILE *file) {
    assert(!s_lock && file == s_usb_ota_poc_receive_file);
    s_usb_ota_poc_receive_file = nullptr;
    const int result = fclose(file);
    return fail_close ? -1 : result;
}

static void publish_usb_ota_poc(
    coffee_usb_ota_poc_lookup_t lookup,
    const coffee_usb_ota_poc_record_t *record) {
    assert(lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT);
    s_usb_ota_poc_record = *record;
    s_usb_ota_poc_status_lookup = s_usb_ota_poc_lookup = lookup;
    s_usb_ota_poc_status_record = *record;
}

static bool xQueueSend(void *, const OtaCommand *, unsigned);
static void vTaskDelay(int);

// COFFEE_RECEIVE_PLATFORM

#define fopen open_slot
#define fclose close_slot
#include "usb_receiver.inc.hpp"
#undef fopen
#undef fclose
#include "usb_receiver_api.inc.hpp"

static void run_worker(const OtaCommand &command) {
    // A previous turn can leave unrelated bytes in the I/O workspace.
    StorageFiles files;
    memset(files.bytes, 0x5a, sizeof(files.bytes));
    assert(coffee_receive_execute(&command, true, files.bytes));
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
    if (delay_send) deferred = *command;
    else run_worker(*command);
    return true;
}

static void vTaskDelay(int) {
    if (!delay_send) return;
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

static void prepare() {
    assert(!s_usb_ota_poc_receive_file && !hash_initialized && !coffee_update_busy());
    s_usb_ota_poc_status_lookup = s_usb_ota_poc_lookup = COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
    assert(coffee_usb_ota_poc_record_init(&s_usb_ota_poc_record, 10,
                                          kGoodSha, kGoodRelease));
    s_usb_ota_poc_status_record = s_usb_ota_poc_record;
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
                                 size_t tail_bytes) {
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
    const uint32_t job_id = coffee_data_plane_usb_ota_poc_http_receive_stream(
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
    s_usb_ota_poc_status_lookup = s_usb_ota_poc_lookup = COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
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
    assert(s_persist_calls == 1 && s_usb_ota_poc_record.good_slot == 0);
    assert(!strcmp(s_usb_ota_poc_record.slots[0].sha256, sha));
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
    ++s_usb_ota_poc_record.generation;
    coffee_usb_ota_poc_seal(&s_usb_ota_poc_record);
    run_worker(deferred);
    assert(state(queued) == 3 && !selections);
    s_usb_ota_poc_record = record;
    coffee_release_payload_id = kCandidateRelease;
    assert(state(request()) == 3 && !selections);
    coffee_release_payload_id = kGoodRelease;
    reject_selection = true;
    assert(state(request()) == 3 && selections == 1 && !restarts);
    reject_selection = false;
    assert(state(request()) == 2 && selections == 2 && restarts == 1);
    assert(!memcmp(&record, &s_usb_ota_poc_record, sizeof(record)));
}

int main() {
    // The failed board retained ~7 KiB of internal RTC RAM while DMA memory
    // fell to 43--67 bytes. Even when an 8 KiB DMA allocation succeeds, keep
    // that pool available for the receive task and Wi-Fi window/ACK traffic.
    void *receive_buffer = allocate_usb_ota_poc_receive_buffer();
    assert(receive_buffer && allocation_calls == 1 &&
           allocation_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    free(receive_buffer);
    internal_available = false;
    allocation_calls = 0;
    receive_buffer = allocate_usb_ota_poc_receive_buffer();
    assert(receive_buffer && allocation_calls == 1 &&
           allocation_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    free(receive_buffer);
    psram_available = false;
    internal_available = true;
    allocation_calls = 0;
    assert(allocate_usb_ota_poc_receive_buffer() == nullptr);
    assert(allocation_calls == 1 &&
           !(allocation_caps & (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)));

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
    prepare();
    refuse_send = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(!opened && s_free_calls == 1 && !client_lease && !client_block);
    refuse_send = false;
    s_fail_persist = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(!opened && s_free_calls == 2 && !removed);
    prepare();
    fail_open = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(opened == 1 && s_free_calls == 1 && removed == 1);
    prepare();
    fail_hash_start = true;
    assert(!begin(sizeof(kImage), expected_sha));
    assert(opened == 1 && s_free_calls == 1 && removed == 1);
    assert(!hash_initialized && !s_usb_ota_poc_receive_file);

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
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_READY);
    assert(s_sync_calls == 1 && s_persist_calls == 1 && s_free_calls == 1);
    assert(stats.write_total_us > 0);
    assert(stats.fwrite_us > 0);
    assert(stats.sha_update_us > 0);
    assert(stats.storage_wait_us > 0);
    assert(stats.finish_us > 0);
    assert(stats.sync_us > 0);
    activate(finished_record);

    reset(sizeof(kImage), expected_sha);
    s_fail_short_write = true;
    uint32_t received = 0;
    memcpy(client_block, kImage, 16);
    assert(!coffee_data_plane_usb_ota_poc_receive_write(
        client_lease, 16, &received));
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           !s_free_calls && !hash_calls);
    assert(!coffee_data_plane_usb_ota_poc_receive_write(client_lease, 16, &received));
    assert(s_write_calls == 1);
    assert(coffee_data_plane_usb_ota_poc_receive_abort(client_lease));
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_chunk(kImage, 16);
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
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
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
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
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_full_image();
    s_fail_persist = true;
    assert(!coffee_data_plane_usb_ota_poc_receive_finish(client_lease, &stats, &finished_record));
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 1 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha, true);
    const uint32_t http_job = stream_http_body(expected_sha, 0,
        sizeof(kImage), kImage, 5, kImage + 5, sizeof(kImage) - 5);
    assert(http_job == s_http_job_id && s_http_job_state == 2);
    assert(s_sync_calls == 1 && s_free_calls == 0);
    coffee_ota_upload_status_t upload_status = {};
    assert(dual_slot_ota_status(expected_sha, &upload_status));
    assert(upload_status.backend == COFFEE_OTA_BACKEND_DUAL_SLOT &&
           upload_status.state == kOtaReceiving &&
           upload_status.received_bytes == sizeof(kImage) &&
           upload_status.generation == s_usb_ota_poc_status_record.generation &&
           upload_status.slot == 1);
    uint32_t usb_ack = 0;
    assert(!coffee_data_plane_usb_ota_poc_receive_write(
        client_lease, 1, &usb_ack));
    assert(coffee_data_plane_usb_ota_poc_http_receive_complete(expected_sha));
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_READY &&
           s_usb_ota_poc_record.generation == 3 && s_sync_calls == 2 &&
           s_free_calls == 1);
    assert(strcmp(s_usb_ota_poc_record.slots[1].sha256, expected_sha) == 0);
    assert(dual_slot_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaStaged &&
           upload_status.generation == s_usb_ota_poc_record.generation &&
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
    assert(dual_slot_ota_status(expected_sha, &upload_status));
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
    assert(dual_slot_ota_status(resume_sha, &upload_status));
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
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_READY);

    reset(sizeof(kImage), expected_sha, true);
    const uint32_t short_http_job = stream_http_body(expected_sha, 0,
        sizeof(kImage), kImage, 5, kImage + 5, 7);
    assert(short_http_job == s_http_job_id && s_http_job_state == 3);
    assert(dual_slot_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaReceiving &&
           upload_status.received_bytes == 0 && s_sync_calls == 0 &&
           s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD);
    assert(!coffee_data_plane_usb_ota_poc_http_receive_complete(expected_sha));
    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_free_calls == 1 && s_sync_calls == 0);
    assert(dual_slot_ota_status(expected_sha, &upload_status));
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
    assert(dual_slot_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaFailed && !upload_status.received_bytes);
    assert(!coffee_data_plane_usb_ota_poc_http_receive_complete(expected_sha));
    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));
    assert(s_free_calls == 1 && !coffee_update_busy());

    // A full default-batch reinstall left both slots holding the same image;
    // querying that image must report the confirmed slot, not a failed backup.
    s_usb_ota_poc_record.slots[1] = s_usb_ota_poc_record.slots[0];
    for (uint8_t good = 0; good < 2; ++good) {
        s_usb_ota_poc_record.good_slot = good;
        s_usb_ota_poc_record.state = COFFEE_USB_OTA_POC_GOOD;
        coffee_usb_ota_poc_seal(&s_usb_ota_poc_record);
        s_usb_ota_poc_status_record = s_usb_ota_poc_record;
        assert(dual_slot_ota_status(kGoodSha, &upload_status));
        assert(upload_status.state == kOtaConfirmed && upload_status.slot == good);

        s_usb_ota_poc_record.state = COFFEE_USB_OTA_POC_READY;
        coffee_usb_ota_poc_seal(&s_usb_ota_poc_record);
        s_usb_ota_poc_status_record = s_usb_ota_poc_record;
        assert(dual_slot_ota_status(kGoodSha, &upload_status));
        assert(upload_status.state == kOtaStaged && upload_status.slot == (good ^ 1U));
    }

    std::puts("USB POC production writer/finalizer ownership witnesses passed");
    return 0;
}
