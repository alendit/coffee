// Inserts production OTA stream, completion and admission functions with fakes.
#include "data_plane.h"
#include "coffee_text.h"
#include "network_stream.h"
#include "ota_image_identity.h"
#include "ota_journal.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <unistd.h>
// COFFEE_COMMAND
typedef struct esp_partition_t {
    uint32_t address;
    size_t size;
} esp_partition_t;
constexpr int ESP_OK = 0;
constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2,
              MALLOC_CAP_INTERNAL = 4, MALLOC_CAP_DMA = 8;
// COFFEE_STORAGE_YIELD_CONSTANT
// COFFEE_DMA_BUFFER_CONSTANT
constexpr uint8_t kOtaIdle=0, kOtaQueued=1, kOtaReceiving=2,
                  kOtaStaged=5, kOtaFailed=7;
constexpr uint8_t kOtaConfirmed=8, kOtaVerifying=3;
constexpr uint8_t kOtaCommandBegin=1;
constexpr uint8_t kOtaCommandStream=6, kOtaCommandComplete=3;
constexpr uint8_t kOtaCommandCandidateRestore=7;

struct mbedtls_sha256_context {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
    bool started;
};
void mbedtls_sha256_init(mbedtls_sha256_context *context) {
    memset(context, 0, sizeof(*context));
}
int mbedtls_sha256_starts(mbedtls_sha256_context *context, int is384) {
    if (is384 != 0) return -1;
    context->length = 0;
    context->started = true;
    return 0;
}
int mbedtls_sha256_update(mbedtls_sha256_context *context,
                          const unsigned char *bytes, size_t length) {
    if (!context->started) return -1;
    if (context->length + length > context->capacity) {
        size_t capacity = context->capacity == 0 ? 4096 : context->capacity;
        while (capacity < context->length + length) capacity *= 2;
        void *grown = realloc(context->bytes, capacity);
        if (grown == nullptr) return -1;
        context->bytes = static_cast<uint8_t *>(grown);
        context->capacity = capacity;
    }
    memcpy(context->bytes + context->length, bytes, length);
    context->length += length;
    return 0;
}
static void fake_sha256(const uint8_t *bytes, size_t length, uint8_t digest[32]) {
    memset(digest, 0, 32);
    for (size_t i = 0; i < length; ++i) {
        size_t slot = i % 32;
        digest[slot] = static_cast<uint8_t>(digest[slot] * 33U ^ bytes[i]);
    }
}
int mbedtls_sha256_finish(mbedtls_sha256_context *context,
                          unsigned char digest[32]) {
    if (!context->started) return -1;
    fake_sha256(context->bytes, context->length, digest);
    context->started = false;
    return 0;
}
void mbedtls_sha256_free(mbedtls_sha256_context *context) {
    free(context->bytes);
    memset(context, 0, sizeof(*context));
}

coffee_ota_upload_status_t s_ota_upload = {};
StorageJournal journal = {};
uint8_t s_ota_batch_buffer[512] = {};
bool s_ota_batch_in_use = false;
bool s_ota_restore_or_begin_pending = false;
FILE *s_ota_upload_file = nullptr;
uint32_t s_ota_begin_job_id = 0;
char s_display_ota_rebooting_ack[COFFEE_OTA_ID_BYTES] = {};
char s_ota_upload_temp_path[160] = {};
mbedtls_sha256_context s_ota_upload_hash = {};
coffee_ota_release_scanner_t s_ota_upload_release_scanner = {};
bool s_ota_upload_integrity_active = false;
coffee_usb_ota_poc_lookup_t s_usb_ota_poc_status_lookup =
    COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
bool s_usb_ota_poc_operation_pending = false;
void *s_ota_queue = reinterpret_cast<void *>(1);
int s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
// COFFEE_USB_OTA_POC_HELPERS
OtaCommand queued = {};
unsigned sync_calls = 0, job_state = 0, position = 0, released = 0;
unsigned joined_count = 0;
unsigned file_verifications = 0;
coffee_ota_image_t last_verified_image = COFFEE_OTA_IMAGE_CANDIDATE;
bool backup_file_valid = true;
bool fail_enqueue = false, fail_sync = false, short_write = false;
bool fail_network = false, fail_close = false;
bool fail_dma_alloc = false, fail_spiram_alloc = false;
size_t fail_read_after = SIZE_MAX, read_bytes_total = 0;
unsigned free_calls = 0, close_calls = 0;
struct heap_request_t { size_t bytes; int caps; };
std::vector<heap_request_t> heap_requests;
std::vector<void *> heap_freed;
std::vector<size_t> read_request_lengths, read_actual_lengths;
std::vector<const void *> read_buffers;
std::vector<size_t> write_lengths;
std::vector<const void *> write_buffers;
void *last_dma_buffer = nullptr;
const char *transaction =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
const char *release_id =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
std::vector<uint8_t> body;
std::vector<uint8_t> active_image;
char candidate_path[192] = {};
size_t last_heap_request = 0, partition_read_calls = 0;
size_t stack_samples = 0, task_yields = 0;
uint32_t fail_partition_offset = UINT32_MAX;
bool uart_unchanged = true;

void *heap_caps_malloc(size_t bytes, int caps) {
    last_heap_request = bytes;
    heap_requests.push_back({bytes, caps});
    if ((caps & MALLOC_CAP_DMA) && fail_dma_alloc) return nullptr;
    if ((caps & MALLOC_CAP_SPIRAM) && fail_spiram_alloc) return nullptr;
    void *pointer = malloc(bytes);
    if (pointer != nullptr && (caps & MALLOC_CAP_DMA)) last_dma_buffer = pointer;
    return pointer;
}
void heap_caps_free(void *pointer) {
    if (pointer != nullptr) {
        ++free_calls;
        heap_freed.push_back(pointer);
        free(pointer);
    }
}
int esp_partition_read(const esp_partition_t *partition, uint32_t offset,
                       void *destination, size_t length) {
    ++partition_read_calls;
    if (partition == nullptr || offset == fail_partition_offset ||
        offset > partition->size || length > partition->size - offset ||
        partition->size != active_image.size()) return 1;
    memcpy(destination, active_image.data() + offset, length);
    return ESP_OK;
}
bool activation_uart_unchanged(uint64_t) { return uart_unchanged; }
void storage_sample_stack() { ++stack_samples; }
void vTaskDelay(unsigned) { ++task_yields; }

static void digest_hex(const std::vector<uint8_t> &bytes, char output[65]) {
    uint8_t digest[32];
    fake_sha256(bytes.data(), bytes.size(), digest);
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    output[64] = '\0';
}
bool valid_ota_id(const char *id) { return id && strlen(id) == 64; }
void storage_set_operation(const char *, bool) {}
uint64_t now_us() { static uint64_t t = 0; return t += 100; }
void set_ota_state(uint8_t state, const char * = nullptr) {
    s_ota_upload.state = state;
}
bool load_ota_record(StorageJournal &journal) { return journal.available; }
bool verify_ota_file(void *, coffee_ota_image_t image,
                     const coffee_ota_record_t *) {
    ++file_verifications;
    last_verified_image = image;
    return image == COFFEE_OTA_IMAGE_BACKUP && backup_file_valid;
}
void set_job(uint32_t, uint8_t state, const char * = nullptr) {
    assert(!s_ota_batch_in_use);
    job_state = state;
}
void ota_job_failed(uint32_t id, const char *error) {
    s_ota_upload.state = kOtaFailed;
    set_job(id, 3, error);
}
bool enqueue_ota(OtaCommand *command) {
    if (fail_enqueue) return false;
    command->job_id = 1;
    queued = *command;
    job_state = 1;
    return true;
}
void make_ota_path(char *path, size_t capacity, const char *, const char *suffix) {
    snprintf(path, capacity, "%s.%s", s_ota_upload_temp_path, suffix);
}
bool coffee_network_stream_start(int, const uint8_t *prefix, size_t length,
                                 uint32_t body_bytes) {
    assert(length == 3 && memcmp(prefix, "abc", 3) == 0);
    assert(body_bytes == body.size());
    position = 0;
    return true;
}
bool coffee_network_stream_next(const uint8_t **bytes, size_t *length) {
    if (position == body.size()) return false;
    *bytes = body.data() + position;
    *length = body.size() - position < 65536 ? body.size() - position : 65536;
    position += *length;
    return true;
}
void coffee_network_stream_release() { ++released; }
const char *coffee_network_stream_finish() {
    ++joined_count;
    return fail_network ? "closed" : nullptr;
}
bool sync_file(FILE *file) {
    ++sync_calls;
    assert(s_ota_batch_in_use);
    assert(joined_count > 0);
    return !fail_sync && fflush(file) == 0;
}
size_t write_bytes(const void *ptr, size_t size, size_t count, FILE *file) {
    write_lengths.push_back(size * count);
    write_buffers.push_back(ptr);
    return short_write ? count - 1 : std::fwrite(ptr, size, count, file);
}
size_t read_bytes(void *ptr, size_t size, size_t count, FILE *file) {
    read_request_lengths.push_back(size * count);
    read_buffers.push_back(ptr);
    if (size != 0 && read_bytes_total >= fail_read_after) return 0;
    if (size != 0 && size * count > fail_read_after - read_bytes_total) {
        count = (fail_read_after - read_bytes_total) / size;
    }
    size_t result = std::fread(ptr, size, count, file);
    read_bytes_total += size * result;
    read_actual_lengths.push_back(size * result);
    return result;
}
int close_file(FILE *file) {
    ++close_calls;
    int result = std::fclose(file);
    return fail_close ? EOF : result;
}
#define fwrite write_bytes
#define fread read_bytes
#define fclose close_file
// COFFEE_HASH_FILE
// COFFEE_INTEGRITY
// COFFEE_BACKUP_COPY
// COFFEE_BACKUP_REUSE
// COFFEE_FUNCTIONS
#undef fwrite
#undef fread
#undef fclose

static void remove_test_files() {
    if (candidate_path[0] != '\0') remove(candidate_path);
    if (s_ota_upload_temp_path[0] != '\0') remove(s_ota_upload_temp_path);
}

static void reset(size_t image_bytes = 1024 * 1024) {
    if (s_ota_upload_file != nullptr) std::fclose(s_ota_upload_file);
    s_ota_upload_file = nullptr;
    ota_upload_integrity_reset();
    remove_test_files();
    body.assign(image_bytes, 42);
    const char marker[] = "COFFEE_RELEASE_ID:";
    const size_t identity_bytes = sizeof(marker) - 1 + 64;
    assert(body.size() >= identity_bytes);
    const size_t marker_offset = body.size() >= 65536 - 7 + identity_bytes ?
        65536 - 7 : body.size() - identity_bytes;
    memcpy(body.data() + marker_offset, marker, sizeof(marker) - 1);
    memcpy(body.data() + marker_offset + sizeof(marker) - 1, release_id, 64);

    char template_path[] = "/tmp/coffee-ota-batch-XXXXXX";
    int descriptor = mkstemp(template_path);
    assert(descriptor >= 0);
    close(descriptor);
    snprintf(s_ota_upload_temp_path, sizeof(s_ota_upload_temp_path), "%s",
             template_path);
    snprintf(candidate_path, sizeof(candidate_path), "%s.candidate",
             template_path);
    s_ota_upload_file = fopen(s_ota_upload_temp_path, "wb+");
    assert(s_ota_upload_file);
    assert(setvbuf(s_ota_upload_file, nullptr, _IONBF, 0) == 0);

    s_ota_upload = {};
    s_ota_upload.state = kOtaReceiving;
    s_ota_upload.size_bytes = body.size();
    strcpy(s_ota_upload.transaction_id, transaction);
    strcpy(s_ota_upload.release_id, release_id);
    digest_hex(body, s_ota_upload.sha256);
    s_ota_batch_in_use = false;
    s_ota_restore_or_begin_pending = false;
    sync_calls = job_state = position = released = joined_count = 0;
    fail_enqueue = fail_sync = short_write = fail_network = fail_close = false;
    fail_dma_alloc = fail_spiram_alloc = false;
    fail_read_after = SIZE_MAX;
    read_bytes_total = free_calls = close_calls = 0;
    last_heap_request = 0;
    heap_requests.clear();
    heap_freed.clear();
    read_request_lengths.clear();
    read_actual_lengths.clear();
    read_buffers.clear();
    write_lengths.clear();
    write_buffers.clear();
    last_dma_buffer = nullptr;
    assert(ota_upload_integrity_begin());
}

static uint32_t submit() {
    return coffee_data_plane_ota_upload_stream(
        transaction, 0, 12, reinterpret_cast<const uint8_t *>("abc"), 3,
        body.size());
}

static bool read_candidate_matches_body() {
    FILE *file = fopen(candidate_path, "rb");
    if (!file) return false;
    std::vector<uint8_t> actual(body.size());
    bool matches = fread(actual.data(), 1, actual.size(), file) == actual.size() &&
                   actual == body;
    std::fclose(file);
    return matches;
}

static bool test_candidate_restore_staged_admission() {
    reset();
    if (s_ota_upload_file != nullptr) std::fclose(s_ota_upload_file);
    s_ota_upload_file = nullptr;
    ota_upload_integrity_reset();
    const char *requested =
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
    uint8_t allowed_states[] = {kOtaIdle, kOtaStaged, kOtaConfirmed};
    for (uint8_t state : allowed_states) {
        s_ota_upload.state = state;
        uint32_t job = coffee_data_plane_ota_candidate_restore(
            requested, body.size(), s_ota_upload.sha256, release_id);
        if (job == 0 || queued.kind != kOtaCommandCandidateRestore ||
            !s_ota_restore_or_begin_pending) return false;
        s_ota_restore_or_begin_pending = false;
        job_state = 0;
    }
    uint8_t active_states[] = {kOtaReceiving, kOtaVerifying, kOtaFailed};
    for (uint8_t state : active_states) {
        s_ota_upload.state = state;
        if (coffee_data_plane_ota_candidate_restore(
                requested, body.size(), s_ota_upload.sha256, release_id) != 0) return false;
        if (job_state != 0 || s_ota_restore_or_begin_pending) return false;
    }
    s_ota_upload.state = kOtaStaged;
    s_ota_restore_or_begin_pending = true;
    if (coffee_data_plane_ota_candidate_restore(
            requested, body.size(), s_ota_upload.sha256, release_id) != 0) return false;
    s_ota_restore_or_begin_pending = false;
    if (job_state != 0) return false;
    s_ota_batch_in_use = true;
    if (coffee_data_plane_ota_candidate_restore(
            requested, body.size(), s_ota_upload.sha256, release_id) != 0) return false;
    s_ota_batch_in_use = false;
    remove_test_files();
    return true;
}

static bool test_legacy_admission_is_fenced_by_usb_poc_authority() {
    reset();
    s_usb_ota_poc_status_lookup = COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
    const char *requested =
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
    if (coffee_data_plane_ota_upload_begin(
            requested, body.size(), s_ota_upload.sha256, release_id) != 0 ||
        coffee_data_plane_ota_candidate_restore(
            requested, body.size(), s_ota_upload.sha256, release_id) != 0 ||
        coffee_data_plane_ota_upload_stream(
            transaction, 0, 12, nullptr, 0, 1) != 0 ||
        coffee_data_plane_ota_upload_complete(transaction) != 0 ||
        s_ota_restore_or_begin_pending || job_state != 0) return false;
    s_usb_ota_poc_status_lookup = COFFEE_USB_OTA_POC_LOOKUP_CORRUPT;
    if (coffee_data_plane_ota_candidate_restore(
            requested, body.size(), s_ota_upload.sha256, release_id) != 0) {
        return false;
    }
    s_usb_ota_poc_status_lookup = COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
    s_usb_ota_poc_operation_pending = true;
    const bool blocked = coffee_data_plane_ota_upload_stream(
        transaction, 0, 12, nullptr, 0, 1) == 0;
    s_usb_ota_poc_operation_pending = false;
    return blocked;
}

static bool test_same_transaction_backup_reuse_verifies_only_backup() {
    reset();
    strcpy(journal.selected().transaction_id, transaction);
    strcpy(journal.selected().candidate_sha256, s_ota_upload.sha256);
    strcpy(journal.selected().candidate_release_id, release_id);
    journal.selected().candidate_bytes = body.size();
    journal.selected().phase = COFFEE_OTA_PHASE_BACKUP_VERIFIED;
    journal.available = true;
    file_verifications = 0;
    backup_file_valid = true;
    assert(ota_backup_matches_candidate(journal, transaction, body.size(),
                                        s_ota_upload.sha256, release_id));
    assert(file_verifications == 1 &&
           last_verified_image == COFFEE_OTA_IMAGE_BACKUP);

    file_verifications = 0;
    assert(!ota_backup_matches_candidate(journal, transaction, body.size() + 1,
                                         s_ota_upload.sha256, release_id));
    assert(file_verifications == 0);
    file_verifications = 0;
    backup_file_valid = false;
    assert(!ota_backup_matches_candidate(journal, transaction, body.size(),
                                         s_ota_upload.sha256, release_id));
    assert(file_verifications == 1 &&
           last_verified_image == COFFEE_OTA_IMAGE_BACKUP);
    backup_file_valid = true;
    journal.available = false;
    remove_test_files();
    return true;
}

static bool test_hash_file_uses_dma_reads_with_psram_fallback() {
    std::vector<uint8_t> content(9000);
    for (size_t i = 0; i < content.size(); ++i) {
        content[i] = static_cast<uint8_t>(i * 17U + 3U);
    }
    char template_path[] = "/tmp/coffee-ota-hash-XXXXXX";
    int descriptor = mkstemp(template_path);
    assert(descriptor >= 0);
    close(descriptor);
    FILE *file = fopen(template_path, "wb");
    assert(file != nullptr);
    assert(std::fwrite(content.data(), 1, content.size(), file) == content.size());
    assert(std::fclose(file) == 0);

    char expected[65] = {}, actual[65] = {};
    digest_hex(content, expected);
    heap_requests.clear();
    heap_freed.clear();
    read_request_lengths.clear();
    read_actual_lengths.clear();
    fail_dma_alloc = fail_spiram_alloc = false;
    fail_read_after = SIZE_MAX;
    read_bytes_total = free_calls = close_calls = 0;
    assert(hash_file(template_path, content.size(), actual));
    assert(strcmp(actual, expected) == 0);
    assert(heap_requests.size() == 1 &&
           heap_requests[0].bytes == kOtaDmaBufferBytes &&
           heap_requests[0].caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                     MALLOC_CAP_8BIT));
    assert(read_request_lengths == std::vector<size_t>({4096, 4096, 4096}));
    assert(read_actual_lengths == std::vector<size_t>({4096, 4096, 808}));
    assert(read_buffers.size() == 3 &&
           std::all_of(read_buffers.begin(), read_buffers.end(),
                       [first = last_dma_buffer](const void *item) {
                           return item == first;
                       }));
    assert(reinterpret_cast<uintptr_t>(last_dma_buffer) % 4 == 0);
    assert(free_calls == 1 && heap_freed[0] == last_dma_buffer &&
           close_calls == 1);

    heap_requests.clear();
    heap_freed.clear();
    read_request_lengths.clear();
    read_actual_lengths.clear();
    read_buffers.clear();
    fail_dma_alloc = true;
    read_bytes_total = free_calls = close_calls = 0;
    memset(actual, 0, sizeof(actual));
    assert(hash_file(template_path, content.size(), actual));
    assert(strcmp(actual, expected) == 0);
    assert(heap_requests.size() == 2 &&
           heap_requests[0].bytes == kOtaDmaBufferBytes &&
           heap_requests[0].caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                     MALLOC_CAP_8BIT) &&
           heap_requests[1].bytes == COFFEE_NETWORK_BLOCK_BYTES &&
           heap_requests[1].caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(read_request_lengths == std::vector<size_t>({COFFEE_NETWORK_BLOCK_BYTES}));
    assert(read_actual_lengths == std::vector<size_t>({content.size()}));
    assert(read_buffers.size() == 1 && read_buffers[0] == heap_freed[0]);
    assert(free_calls == 1 && close_calls == 1);

    heap_requests.clear();
    heap_freed.clear();
    read_request_lengths.clear();
    read_actual_lengths.clear();
    read_buffers.clear();
    fail_spiram_alloc = true;
    read_bytes_total = free_calls = close_calls = 0;
    assert(!hash_file(template_path, content.size(), actual));
    assert(heap_requests.size() == 2 && read_request_lengths.empty());
    assert(free_calls == 0 && close_calls == 1);

    heap_requests.clear();
    heap_freed.clear();
    read_request_lengths.clear();
    read_actual_lengths.clear();
    read_buffers.clear();
    fail_dma_alloc = fail_spiram_alloc = false;
    fail_read_after = 4096 + 100;
    read_bytes_total = free_calls = close_calls = 0;
    assert(!hash_file(template_path, content.size(), actual));
    assert(read_actual_lengths == std::vector<size_t>({4096, 100}));
    assert(free_calls == 1 && close_calls == 1);
    fail_read_after = SIZE_MAX;
    remove(template_path);
    return true;
}

static bool test_active_backup_copy_uses_dma_buffer_with_psram_fallback() {
    active_image.assign(COFFEE_NETWORK_BLOCK_BYTES * 4 + 13, 37);
    esp_partition_t partition = {0, active_image.size()};
    FILE *backup = tmpfile();
    assert(backup != nullptr);
    char digest[65] = {};
    char error[64] = {};
    heap_requests.clear();
    heap_freed.clear();
    write_lengths.clear();
    write_buffers.clear();
    free_calls = 0;
    last_heap_request = partition_read_calls = stack_samples = task_yields = 0;
    uart_unchanged = true;
    fail_partition_offset = UINT32_MAX;
    assert(copy_active_main_to_backup(&partition, active_image.size(), 100,
                                      backup, digest, error));
    assert(last_heap_request == kOtaDmaBufferBytes);
    assert(heap_requests.size() == 1 &&
           heap_requests[0].caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                     MALLOC_CAP_8BIT));
    assert(partition_read_calls == 65 && stack_samples == 4 && task_yields == 4);
    assert(write_lengths.size() == 65 &&
           write_lengths.back() == 13 && write_buffers.size() == 65);
    for (size_t i = 0; i < 64; ++i) {
        assert(write_lengths[i] == kOtaDmaBufferBytes);
        assert(write_buffers[i] == last_dma_buffer);
    }
    assert(write_buffers.back() == last_dma_buffer);
    assert(reinterpret_cast<uintptr_t>(last_dma_buffer) % 4 == 0);
    assert(free_calls == 1 && heap_freed[0] == last_dma_buffer);
    std::vector<uint8_t> copied(active_image.size());
    rewind(backup);
    assert(fread(copied.data(), 1, copied.size(), backup) == copied.size());
    assert(copied == active_image);
    char expected[65];
    digest_hex(active_image, expected);
    assert(strcmp(digest, expected) == 0);
    std::fclose(backup);

    backup = tmpfile();
    assert(backup != nullptr);
    heap_requests.clear();
    heap_freed.clear();
    write_lengths.clear();
    write_buffers.clear();
    fail_dma_alloc = true;
    free_calls = partition_read_calls = stack_samples = task_yields = 0;
    fail_partition_offset = UINT32_MAX;
    error[0] = '\0';
    assert(copy_active_main_to_backup(&partition, active_image.size(), 100,
                                      backup, digest, error));
    assert(heap_requests.size() == 2 &&
           heap_requests[0].bytes == kOtaDmaBufferBytes &&
           heap_requests[0].caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                     MALLOC_CAP_8BIT) &&
           heap_requests[1].bytes == COFFEE_NETWORK_BLOCK_BYTES &&
           heap_requests[1].caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(partition_read_calls == 5 && stack_samples == 4 && task_yields == 4);
    assert(write_lengths == std::vector<size_t>({
        COFFEE_NETWORK_BLOCK_BYTES, COFFEE_NETWORK_BLOCK_BYTES,
        COFFEE_NETWORK_BLOCK_BYTES, COFFEE_NETWORK_BLOCK_BYTES, 13}));
    assert(write_buffers.size() == 5 &&
           std::all_of(write_buffers.begin(), write_buffers.end(),
                       [first = write_buffers[0]](const void *item) {
                           return item == first;
                       }));
    std::vector<uint8_t> fallback_copy(active_image.size());
    rewind(backup);
    assert(fread(fallback_copy.data(), 1, fallback_copy.size(), backup) ==
           fallback_copy.size());
    assert(fallback_copy == active_image && strcmp(digest, expected) == 0);
    assert(free_calls == 1);
    std::fclose(backup);
    fail_dma_alloc = false;

    backup = tmpfile();
    assert(backup != nullptr);
    error[0] = '\0';
    partition_read_calls = 0;
    fail_partition_offset = kOtaDmaBufferBytes;
    heap_requests.clear();
    heap_freed.clear();
    free_calls = 0;
    assert(!copy_active_main_to_backup(&partition, active_image.size(), 100,
                                       backup, digest, error));
    assert(partition_read_calls == 2 && free_calls == 1 &&
           strstr(error, "copy failed") != nullptr);
    std::fclose(backup);

    backup = tmpfile();
    assert(backup != nullptr);
    error[0] = '\0';
    fail_partition_offset = UINT32_MAX;
    heap_requests.clear();
    heap_freed.clear();
    free_calls = partition_read_calls = 0;
    write_lengths.clear();
    short_write = true;
    assert(!copy_active_main_to_backup(&partition, active_image.size(), 100,
                                       backup, digest, error));
    assert(partition_read_calls == 1 && write_lengths.size() == 1 &&
           free_calls == 1 && strstr(error, "copy failed") != nullptr);
    short_write = false;
    std::fclose(backup);

    backup = tmpfile();
    assert(backup != nullptr);
    error[0] = '\0';
    uart_unchanged = false;
    partition_read_calls = 0;
    heap_requests.clear();
    heap_freed.clear();
    free_calls = 0;
    assert(!copy_active_main_to_backup(&partition, active_image.size(), 100,
                                       backup, digest, error));
    assert(partition_read_calls == 0 && free_calls == 1 &&
           strstr(error, "UART activity") != nullptr);
    uart_unchanged = true;
    std::fclose(backup);
    return true;
}

int main() {
    reset();
    assert(submit());
    assert(!submit());
    process_ota_stream(queued, true);
    assert(job_state == 2 && sync_calls == 1 && released == 16 && joined_count == 1);
    assert(s_ota_upload.received_bytes == body.size());
    assert(s_ota_upload.write_batches == 16);
    assert(heap_requests.size() == 1 &&
           heap_requests[0].bytes == kOtaDmaBufferBytes &&
           heap_requests[0].caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                     MALLOC_CAP_8BIT));
    assert(write_lengths.size() == 256 && free_calls == 1 &&
           heap_freed.size() == 1 && heap_freed[0] == last_dma_buffer);
    for (size_t i = 0; i < write_lengths.size(); ++i) {
        assert(write_lengths[i] == kOtaDmaBufferBytes);
        assert(write_buffers[i] == last_dma_buffer);
    }
    rewind(s_ota_upload_file);
    std::vector<uint8_t> actual(body.size());
    assert(fread(actual.data(), 1, actual.size(), s_ota_upload_file) == actual.size());
    assert(actual == body);
    assert(coffee_data_plane_ota_upload_complete(transaction));
    process_ota_complete(queued);
    assert(job_state == 2 && s_ota_upload.state == kOtaStaged);
    assert(sync_calls == 1 && s_ota_upload_file == nullptr);
    assert(read_candidate_matches_body());

    reset(COFFEE_NETWORK_BLOCK_BYTES + 13);
    assert(submit());
    process_ota_stream(queued, true);
    assert(job_state == 2 && sync_calls == 1 && released == 2 && joined_count == 1);
    assert(s_ota_upload.received_bytes == body.size() &&
           s_ota_upload.write_batches == 2 && free_calls == 1);
    assert(write_lengths.size() == 17 &&
           write_lengths.back() == 13 && write_buffers.size() == 17);
    for (size_t i = 0; i < 16; ++i) {
        assert(write_lengths[i] == kOtaDmaBufferBytes);
        assert(write_buffers[i] == last_dma_buffer);
    }
    assert(write_buffers.back() == last_dma_buffer);
    rewind(s_ota_upload_file);
    actual.assign(body.size(), 0);
    assert(fread(actual.data(), 1, actual.size(), s_ota_upload_file) == actual.size());
    assert(actual == body);

    reset();
    fail_dma_alloc = true;
    assert(submit());
    process_ota_stream(queued, true);
    assert(job_state == 2 && s_ota_upload.received_bytes == body.size() &&
           s_ota_upload.write_batches == 16 && free_calls == 0);
    assert(heap_requests.size() == 1 &&
           heap_requests[0].caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                     MALLOC_CAP_8BIT));
    assert(write_lengths == std::vector<size_t>(16, body.size() / 16));
    assert(write_buffers.size() == 16 && write_buffers[0] == body.data());
    for (size_t i = 0; i < write_buffers.size(); ++i) {
        assert(write_buffers[i] == body.data() + i * COFFEE_NETWORK_BLOCK_BYTES);
    }
    rewind(s_ota_upload_file);
    actual.assign(body.size(), 0);
    assert(fread(actual.data(), 1, actual.size(), s_ota_upload_file) == actual.size());
    assert(actual == body);

    reset();
    body[100] ^= 1;
    assert(submit());
    process_ota_stream(queued, true);
    assert(s_ota_upload.received_bytes == body.size() && sync_calls == 1);
    assert(coffee_data_plane_ota_upload_complete(transaction));
    process_ota_complete(queued);
    assert(job_state == 3 && s_ota_upload.state == kOtaFailed);
    assert(access(candidate_path, F_OK) != 0);

    reset();
    strcpy(s_ota_upload.release_id,
           "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");
    assert(submit());
    process_ota_stream(queued, true);
    assert(coffee_data_plane_ota_upload_complete(transaction));
    process_ota_complete(queued);
    assert(job_state == 3 && s_ota_upload.state == kOtaFailed);
    assert(access(candidate_path, F_OK) != 0);

    reset();
    assert(submit());
    process_ota_stream(queued, true);
    fail_close = true;
    assert(coffee_data_plane_ota_upload_complete(transaction));
    process_ota_complete(queued);
    assert(job_state == 3 && s_ota_upload.state == kOtaFailed);
    assert(access(candidate_path, F_OK) != 0);

    reset();
    fail_enqueue = true;
    assert(!submit() && !s_ota_batch_in_use);
    reset();
    fail_sync = true;
    assert(submit());
    process_ota_stream(queued, true);
    assert(job_state == 3 && s_ota_upload.received_bytes == 0 &&
           !s_ota_batch_in_use && free_calls == 1);
    reset();
    short_write = true;
    assert(submit());
    process_ota_stream(queued, true);
    assert(job_state == 3 && joined_count == 1 && sync_calls == 0 &&
           free_calls == 1);
    reset();
    fail_network = true;
    assert(submit());
    process_ota_stream(queued, true);
    assert(job_state == 3 && s_ota_upload.received_bytes == 0 && sync_calls == 0 &&
           free_calls == 1);
    reset();
    assert(submit());
    process_ota_stream(queued, false);
    assert(job_state == 3 && heap_requests.empty() && free_calls == 0);
    reset();
    assert(!coffee_data_plane_ota_upload_stream(transaction, 1, 12, nullptr, 0, 1));
    assert(!coffee_data_plane_ota_upload_stream(transaction, 0, 12, nullptr, 0,
                                                body.size() + 1));
    assert(test_candidate_restore_staged_admission());
    assert(test_legacy_admission_is_fenced_by_usb_poc_authority());
    assert(test_hash_file_uses_dma_reads_with_psram_fallback());
    assert(test_active_backup_copy_uses_dma_buffer_with_psram_fallback());
    assert(test_same_transaction_backup_reuse_verifies_only_backup());
    remove_test_files();
    puts("PASS OTA stream integrity, backup copy and durable ownership");
}
