// Production-extracted USB POC storage owner commands with fake IDF/file I/O.
#include "usb_ota_poc.h"
#include "network_stream.h"
#include "data_plane.h"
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

static int ignore_remove(const char *path) {
    (void)path;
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
static constexpr uint8_t kOtaCommandPocReceiveWrite = 11;
static constexpr uint8_t kOtaCommandPocReceiveFinish = 12;
static constexpr uint8_t kOtaCommandPocReceiveAbort = 13;
static constexpr uint8_t kOtaCommandPocReceiveHttpStream = 14;
static constexpr uint8_t kOtaIdle = coffee_ota_display::kIdle;
static constexpr uint8_t kOtaReceiving = coffee_ota_display::kReceiving;
static constexpr uint8_t kOtaStaged = coffee_ota_display::kStaged;
static constexpr uint8_t kOtaActivating = coffee_ota_display::kActivating;
static constexpr uint8_t kOtaFailed = coffee_ota_display::kFailed;
static constexpr uint8_t kOtaConfirmed = coffee_ota_display::kConfirmed;
static constexpr uint32_t kOtaHttpBatchMaxBytes = 1024U * 1024U;
struct OtaCommand {
    uint32_t job_id;
    uint32_t length;
    uint32_t offset;
    int socket_fd;
    uint16_t prefix_length;
    uint8_t kind;
    uint8_t poc_target_slot;
    bool machine_off;
    bool poc_http;
    uint32_t expected_generation;
    char transaction_id[65];
    char sha256[65];
    char release_id[65];
    uint8_t *poc_buffer;
    uint32_t poc_lease;
};

static coffee_usb_ota_poc_record_t s_usb_ota_poc_record = {};
static coffee_usb_ota_poc_record_t s_usb_ota_poc_status_record = {};
static coffee_usb_ota_poc_lookup_t s_usb_ota_poc_status_lookup =
    COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
static coffee_usb_ota_poc_upload_t s_usb_ota_poc_upload = {};
static uint8_t *s_usb_ota_poc_receive_buffer = nullptr;
static uint32_t s_usb_ota_poc_receive_lease = 42;
static uint32_t s_usb_ota_poc_received_bytes = 0;
static bool s_usb_ota_poc_http_receive = false;
static uint32_t s_usb_ota_poc_http_durable_bytes = 0;
static uint8_t s_usb_ota_poc_target_slot = 1;
static uint64_t s_usb_ota_poc_write_total_us = 0;
static uint64_t s_usb_ota_poc_fwrite_us = 0;
static uint64_t s_usb_ota_poc_sha_update_us = 0;
static uint64_t s_usb_ota_poc_storage_wait_us = 0;
static uint64_t s_usb_ota_poc_finish_us = 0;
static uint64_t s_usb_ota_poc_sync_us = 0;
static uint64_t s_usb_ota_poc_phase_started_us = 0;
static uint64_t s_usb_ota_poc_block_started_us = 0;
static uint64_t s_usb_ota_poc_wait_started_us = 0;
static uint64_t s_usb_ota_poc_finish_started_us = 0;
static coffee_usb_ota_poc_receive_stats_t s_usb_ota_poc_last_receive_stats = {};
static bool s_usb_ota_poc_receive_active = true;
static bool s_usb_ota_poc_receive_failed = false;
static bool s_usb_ota_poc_receive_begin_pending = false;
static bool s_usb_ota_poc_operation_pending = true;
static bool s_usb_ota_poc_receive_hash_active = true;
static FILE *s_usb_ota_poc_receive_file = nullptr;
static mbedtls_sha256_context s_usb_ota_poc_receive_hash = {};
static uint32_t s_usb_ota_poc_inflight_job_id = 0;
static uint8_t s_usb_ota_poc_inflight_job_state = 0;
static int s_lock = 0;
static uint32_t s_next_job = 1;
static uint32_t s_http_job_id = 0;
static uint8_t s_http_job_state = 0;
static uint8_t s_ota_batch_buffer[512] = {};
static bool s_ota_batch_in_use = false;
static uint32_t s_sync_calls = 0;
static uint32_t s_write_calls = 0;
static uint32_t s_free_calls = 0;
static uint32_t s_storage_release_calls = 0;
static uint32_t s_persist_calls = 0;
static bool s_fail_short_write = false;
static bool s_fail_hash_update = false;
static bool s_fail_sync = false;
static bool s_fail_persist = false;
static uint64_t s_clock_us = 100;
static const char *s_last_job_error = nullptr;

#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

static size_t (*s_real_fwrite)(const void *, size_t, size_t, FILE *) = &fwrite;
#define fwrite test_fwrite
static size_t test_fwrite(const void *data, size_t size, size_t count,
                          FILE *file) {
    ++s_write_calls;
    s_clock_us += 10;
    if (s_fail_short_write && count > 1) {
        return s_real_fwrite(data, size, count - 1, file);
    }
    return s_real_fwrite(data, size, count, file);
}

static void mbedtls_sha256_init(mbedtls_sha256_context *context) {
    context->bytes.clear();
    context->active = false;
}

static int mbedtls_sha256_starts(mbedtls_sha256_context *context, int is384) {
    if (is384) return -1;
    context->bytes.clear();
    context->active = true;
    return 0;
}

static int mbedtls_sha256_update(mbedtls_sha256_context *context,
                                 const unsigned char *bytes, size_t length) {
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

static bool valid_ota_id(const char *value) {
    if (value == nullptr || strlen(value) != 64) return false;
    for (size_t i = 0; i < 64; ++i) {
        const char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

static void set_job(uint32_t job_id, uint8_t state, const char *error = nullptr) {
    if (job_id == s_http_job_id) {
        s_http_job_state = state;
    } else {
        assert(job_id == s_usb_ota_poc_inflight_job_id);
        s_usb_ota_poc_inflight_job_state = state;
    }
    s_last_job_error = error;
}

static void process_usb_ota_poc_http_stream(const OtaCommand &, bool);

static bool enqueue_ota(OtaCommand *command) {
    command->job_id = s_next_job++;
    s_http_job_id = command->job_id;
    s_http_job_state = 0;
    process_usb_ota_poc_http_stream(*command, true);
    return true;
}

static bool coffee_usb_ota_poc_nvs_persist(
    const coffee_usb_ota_poc_record_t *record) {
    ++s_persist_calls;
    return !s_fail_persist && coffee_usb_ota_poc_record_valid(record);
}

static void heap_caps_free(void *pointer) {
    free(pointer);
    ++s_free_calls;
}

static constexpr unsigned MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_DMA = 2,
    MALLOC_CAP_8BIT = 4, MALLOC_CAP_SPIRAM = 8;
static bool internal_available = true, psram_available = true;
static unsigned allocation_caps = 0, allocation_calls = 0;
static void *heap_caps_malloc(size_t length, unsigned caps) {
    assert(length == COFFEE_USB_OTA_POC_BLOCK_BYTES);
    allocation_caps = caps;
    ++allocation_calls;
    if ((caps & MALLOC_CAP_INTERNAL) && !internal_available) return nullptr;
    if ((caps & MALLOC_CAP_SPIRAM) && !psram_available) return nullptr;
    return malloc(length);
}

// COFFEE_RECEIVE_ALLOCATION

static void usb_ota_poc_release_storage(void) {
    ++s_storage_release_calls;
}

static void publish_usb_ota_poc(
    coffee_usb_ota_poc_lookup_t lookup,
    const coffee_usb_ota_poc_record_t *record) {
    assert(lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT);
    s_usb_ota_poc_record = *record;
    s_usb_ota_poc_status_lookup = lookup;
    s_usb_ota_poc_status_record = *record;
}

// COFFEE_RECEIVE_HELPERS

// COFFEE_STATUS_API

// COFFEE_DUAL_SLOT_UPLOAD_STATUS

static void complete_usb_ota_poc_command(uint32_t job_id, uint8_t state,
                                         const char *error = nullptr) {
    set_job(job_id, state, error);
}

static void reset(uint32_t expected_size, const char *expected_sha) {
    memset(&s_usb_ota_poc_record, 0, sizeof(s_usb_ota_poc_record));
    memset(&s_usb_ota_poc_upload, 0, sizeof(s_usb_ota_poc_upload));
    assert(coffee_usb_ota_poc_record_init(&s_usb_ota_poc_record, 10,
                                          kGoodSha, kGoodRelease));
    s_usb_ota_poc_status_lookup = COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
    s_usb_ota_poc_status_record = s_usb_ota_poc_record;
    assert(coffee_usb_ota_poc_begin_upload(&s_usb_ota_poc_record,
        expected_size, expected_sha, kCandidateRelease, false,
        &s_usb_ota_poc_upload));
    s_usb_ota_poc_status_record = s_usb_ota_poc_record;
    s_usb_ota_poc_target_slot = 1;
    s_usb_ota_poc_received_bytes = 0;
    s_usb_ota_poc_write_total_us = 0;
    s_usb_ota_poc_fwrite_us = 0;
    s_usb_ota_poc_sha_update_us = 0;
    s_usb_ota_poc_storage_wait_us = 0;
    s_usb_ota_poc_finish_us = 0;
    s_usb_ota_poc_sync_us = 0;
    s_usb_ota_poc_phase_started_us = 0;
    s_usb_ota_poc_block_started_us = 0;
    s_usb_ota_poc_wait_started_us = 0;
    s_usb_ota_poc_finish_started_us = 0;
    memset(&s_usb_ota_poc_last_receive_stats, 0,
           sizeof(s_usb_ota_poc_last_receive_stats));
    s_usb_ota_poc_receive_buffer = static_cast<uint8_t *>(malloc(
        COFFEE_USB_OTA_POC_BLOCK_BYTES));
    assert(s_usb_ota_poc_receive_buffer != nullptr);
    s_usb_ota_poc_receive_lease = 42;
    s_usb_ota_poc_receive_active = true;
    s_usb_ota_poc_receive_failed = false;
    s_usb_ota_poc_http_receive = false;
    s_usb_ota_poc_http_durable_bytes = 0;
    s_usb_ota_poc_receive_hash_active = true;
    s_usb_ota_poc_receive_file = tmpfile();
    assert(s_usb_ota_poc_receive_file != nullptr);
    mbedtls_sha256_init(&s_usb_ota_poc_receive_hash);
    assert(mbedtls_sha256_starts(&s_usb_ota_poc_receive_hash, 0) == 0);
    s_usb_ota_poc_inflight_job_id = 0;
    s_usb_ota_poc_inflight_job_state = 0;
    s_http_job_id = 0;
    s_http_job_state = 0;
    s_ota_batch_in_use = false;
    memset(s_ota_batch_buffer, 0, sizeof(s_ota_batch_buffer));
    s_sync_calls = s_write_calls = s_free_calls = s_persist_calls = 0;
    s_storage_release_calls = 0;
    s_usb_ota_poc_operation_pending = true;
    s_fail_short_write = s_fail_hash_update = s_fail_sync = s_fail_persist = false;
    s_last_job_error = nullptr;
}

static bool enqueue_usb_ota_poc(OtaCommand *command);

// COFFEE_WRITE_POC_BLOCK
// COFFEE_PROCESS_RECEIVE_WRITE
// COFFEE_PROCESS_HTTP_STREAM
// COFFEE_PROCESS_RECEIVE_FINISH
// COFFEE_PROCESS_RECEIVE_ABORT

static bool enqueue_usb_ota_poc(OtaCommand *command) {
    command->job_id = s_next_job++;
    s_usb_ota_poc_inflight_job_id = command->job_id;
    s_usb_ota_poc_inflight_job_state = 0;
    switch (command->kind) {
        case kOtaCommandPocReceiveWrite:
            process_usb_ota_poc_receive_write(*command);
            break;
        case kOtaCommandPocReceiveFinish:
            process_usb_ota_poc_receive_finish(*command);
            break;
        case kOtaCommandPocReceiveAbort:
            process_usb_ota_poc_receive_abort(*command);
            break;
        default:
            return false;
    }
    return true;
}

static bool wait_usb_ota_poc_command(uint32_t job_id, uint32_t timeout_ms,
                                     uint8_t *terminal_state) {
    (void)timeout_ms;
    assert(job_id == s_usb_ota_poc_inflight_job_id);
    *terminal_state = s_usb_ota_poc_inflight_job_state;
    s_usb_ota_poc_inflight_job_id = 0;
    s_usb_ota_poc_inflight_job_state = 0;
    return *terminal_state == 2;
}

// COFFEE_RECEIVE_WRITE_API
// COFFEE_RECEIVE_FINISH_API
// COFFEE_RECEIVE_ABORT_API
// COFFEE_HTTP_RECEIVE_API

static void write_chunk(const uint8_t *bytes, uint32_t length) {
    memcpy(s_usb_ota_poc_receive_buffer, bytes, length);
    uint32_t received = 0;
    assert(coffee_data_plane_usb_ota_poc_receive_write(
        s_usb_ota_poc_receive_lease, length, &received));
    assert(received == s_usb_ota_poc_received_bytes);
    assert(s_usb_ota_poc_receive_buffer != nullptr);
    assert(s_free_calls == 0);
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

    reset(sizeof(kImage), expected_sha);
    const uint8_t stale_bytes[] = {99, 100};
    memcpy(s_usb_ota_poc_receive_buffer, stale_bytes, sizeof(stale_bytes));
    uint32_t stale_received = 0;
    assert(!coffee_data_plane_usb_ota_poc_receive_write(
        s_usb_ota_poc_receive_lease + 1, sizeof(stale_bytes),
        &stale_received));
    assert(s_usb_ota_poc_received_bytes == 0 && s_write_calls == 0 &&
           s_free_calls == 0);
    write_full_image();
    assert(s_usb_ota_poc_received_bytes == sizeof(kImage));
    assert(s_sync_calls == 0 && s_free_calls == 0);
    coffee_usb_ota_poc_receive_stats_t stats = {};
    coffee_usb_ota_poc_record_t finished_record = {};
    const uint32_t completed_lease = s_usb_ota_poc_receive_lease;
    assert(coffee_data_plane_usb_ota_poc_receive_finish(
        completed_lease, &stats, &finished_record));
    assert(finished_record.state == COFFEE_USB_OTA_POC_READY);
    assert(stats.bytes_received == sizeof(kImage));
    assert(stats.block_bytes == COFFEE_USB_OTA_POC_BLOCK_BYTES);
    assert(stats.slot == 1);
    assert(stats.generation == finished_record.generation);
    assert(stats.generation > 0);
    assert(s_usb_ota_poc_receive_buffer == nullptr && s_free_calls == 1);
    assert(s_storage_release_calls == 1);
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_READY);
    assert(s_sync_calls == 1 && s_persist_calls == 1 && s_free_calls == 1);
    assert(stats.write_total_us > 0);
    assert(stats.fwrite_us > 0);
    assert(stats.sha_update_us > 0);
    assert(stats.storage_wait_us > 0);
    assert(stats.finish_us > 0);
    assert(stats.sync_us > 0);

    OtaCommand finish = {};
    finish.kind = kOtaCommandPocReceiveFinish;
    reset(sizeof(kImage), expected_sha);
    s_fail_short_write = true;
    uint32_t received = 0;
    memcpy(s_usb_ota_poc_receive_buffer, kImage, 16);
    assert(!coffee_data_plane_usb_ota_poc_receive_write(
        s_usb_ota_poc_receive_lease, 16, &received));
    assert(s_usb_ota_poc_receive_failed && s_usb_ota_poc_record.state ==
           COFFEE_USB_OTA_POC_GOOD && s_free_calls == 0);
    assert(s_usb_ota_poc_fwrite_us > 0 &&
           s_usb_ota_poc_sha_update_us == 0);
    OtaCommand abort = {};
    abort.job_id = 901;
    abort.kind = kOtaCommandPocReceiveAbort;
    abort.poc_lease = s_usb_ota_poc_receive_lease;
    s_usb_ota_poc_inflight_job_id = abort.job_id;
    process_usb_ota_poc_receive_abort(abort);
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_chunk(kImage, 16);
    OtaCommand partial_finish = {};
    partial_finish.job_id = 902;
    partial_finish.kind = kOtaCommandPocReceiveFinish;
    partial_finish.poc_lease = s_usb_ota_poc_receive_lease;
    s_usb_ota_poc_inflight_job_id = partial_finish.job_id;
    process_usb_ota_poc_receive_finish(partial_finish);
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 0 && s_free_calls == 0);
    abort.job_id = 903;
    abort.poc_lease = s_usb_ota_poc_receive_lease;
    s_usb_ota_poc_inflight_job_id = abort.job_id;
    process_usb_ota_poc_receive_abort(abort);
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_free_calls == 1);

    char wrong_sha[65];
    memcpy(wrong_sha, expected_sha, sizeof(wrong_sha));
    wrong_sha[0] = wrong_sha[0] == '0' ? '1' : '0';
    reset(sizeof(kImage), wrong_sha);
    write_full_image();
    finish.job_id = 906;
    finish.poc_lease = s_usb_ota_poc_receive_lease;
    s_usb_ota_poc_inflight_job_id = finish.job_id;
    process_usb_ota_poc_receive_finish(finish);
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_full_image();
    s_fail_sync = true;
    finish.job_id = 904;
    finish.poc_lease = s_usb_ota_poc_receive_lease;
    s_usb_ota_poc_inflight_job_id = finish.job_id;
    process_usb_ota_poc_receive_finish(finish);
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 0 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    write_full_image();
    s_fail_persist = true;
    finish.job_id = 905;
    finish.poc_lease = s_usb_ota_poc_receive_lease;
    s_usb_ota_poc_inflight_job_id = finish.job_id;
    process_usb_ota_poc_receive_finish(finish);
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_sync_calls == 1 && s_persist_calls == 1 && s_free_calls == 1);

    reset(sizeof(kImage), expected_sha);
    s_usb_ota_poc_http_receive = true;
    const uint32_t http_job = stream_http_body(expected_sha, 0,
        sizeof(kImage), kImage, 5, kImage + 5, sizeof(kImage) - 5);
    assert(http_job == s_http_job_id && s_http_job_state == 2);
    assert(s_usb_ota_poc_received_bytes == sizeof(kImage));
    assert(s_usb_ota_poc_http_durable_bytes == sizeof(kImage));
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
        s_usb_ota_poc_receive_lease, 1, &usb_ack));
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
    reset(static_cast<uint32_t>(large_body.size()), expected_sha);
    s_usb_ota_poc_http_receive = true;
    assert(stream_http_body(expected_sha, 0,
        static_cast<uint32_t>(large_body.size()), large_body.data(), 512,
        large_body.data() + 512, large_body.size() - 512) != 0);
    assert(s_http_job_state == 2);
    assert(s_usb_ota_poc_received_bytes == large_body.size());
    assert(s_usb_ota_poc_http_durable_bytes == large_body.size());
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
    reset(static_cast<uint32_t>(large_body.size()), resume_sha);
    s_usb_ota_poc_http_receive = true;
    assert(stream_http_body(resume_sha, 0, large_body.size(),
        nullptr, 0, large_body.data(), COFFEE_NETWORK_BLOCK_BYTES + 9U) != 0);
    assert(s_http_job_state == 3 && !s_usb_ota_poc_receive_failed);
    assert(s_usb_ota_poc_http_durable_bytes == COFFEE_NETWORK_BLOCK_BYTES);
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

    reset(sizeof(kImage), expected_sha);
    s_usb_ota_poc_http_receive = true;
    const uint32_t short_http_job = stream_http_body(expected_sha, 0,
        sizeof(kImage), kImage, 5, kImage + 5, 7);
    assert(short_http_job == s_http_job_id && s_http_job_state == 3);
    assert(!s_usb_ota_poc_receive_failed &&
           s_usb_ota_poc_http_durable_bytes == 0 && s_sync_calls == 0 &&
           s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD);
    assert(!coffee_data_plane_usb_ota_poc_http_receive_complete(expected_sha));
    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));
    assert(s_usb_ota_poc_record.state == COFFEE_USB_OTA_POC_GOOD &&
           s_free_calls == 1 && s_sync_calls == 0);
    assert(dual_slot_ota_status(expected_sha, &upload_status));
    assert(upload_status.state == kOtaIdle &&
           upload_status.transaction_id[0] == '\0');

    reset(sizeof(kImage), expected_sha);
    s_usb_ota_poc_http_receive = true;
    assert(stream_http_body(expected_sha, 0, sizeof(kImage), kImage, 5,
        kImage + 5, sizeof(kImage) - 5) != 0);
    const uint32_t writes_before_stale = s_write_calls;
    int stale_sockets[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, stale_sockets) == 0);
    uint8_t stale_prefix = 0;
    assert(coffee_data_plane_usb_ota_poc_http_receive_stream(
        expected_sha, 0, stale_sockets[0], &stale_prefix, 1, 1) == 0);
    assert(s_write_calls == writes_before_stale && !s_ota_batch_in_use);
    close(stale_sockets[0]);
    close(stale_sockets[1]);

    assert(coffee_data_plane_usb_ota_poc_http_receive_abort(expected_sha));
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
