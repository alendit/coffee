// Queue, network and SD operations for the storage task replay. Keep the
// production descriptor, file adapter and SHA implementation on this path.
#pragma once
#include <sys/socket.h>
#include <thread>
#include "ota_image_verifier_test_shims/mbedtls/sha256.h"

static OtaCommand pending_update;
static OtaCommand *s_ota_queue = &pending_update;
static int xQueueSend(OtaCommand *queue, const OtaCommand *item, int) {
    if (queue->job_id) return 0;
    *queue = *item;
    return pdTRUE;
}
static int xQueueReceive(OtaCommand *queue, OtaCommand *item, int) {
    if (!queue->job_id) return 0;
    *item = *queue;
    *queue = {};
    return pdTRUE;
}

static std::string update_path(const char *path) {
    assert(!strncmp(path, "/sd/coffee-ota", 14) && !strstr(path, ".."));
    return resource_test::root + (path + 3);
}
static mbedtls_sha256_context s_usb_ota_poc_receive_hash = {};
static void storage_set_operation(const char *name, bool) { storage_set_operation(name); }
static constexpr int MALLOC_CAP_INTERNAL = 4, MALLOC_CAP_DMA = 8;
#define pdMS_TO_TICKS(ms) (ms)
static void vTaskDelay(int ms) { g_now_us += ms * 1000ULL; }

// The replay stops at publication. Reject unexpected partition, panic or
// NVS writes. Activation and recovery have their own partition fixtures.
struct esp_partition_t { uint32_t address, size; };
struct esp_partition_pos_t { uint32_t offset, size; };
struct esp_image_metadata_t { uint32_t image_len; };
using esp_ota_img_states_t = int;
enum { ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0,
       ESP_PARTITION_SUBTYPE_APP_OTA_1, ESP_OTA_IMG_UNDEFINED, ESP_OTA_IMG_VALID,
       ESP_OTA_IMG_PENDING_VERIFY, ESP_ERR_NOT_FOUND = 0x105, ESP_IMAGE_VERIFY_SILENT };
static const esp_partition_t *esp_ota_get_running_partition() { abort(); }
static const esp_partition_t *esp_partition_find_first(int, int, const char *) { abort(); }
static int esp_ota_get_state_partition(const esp_partition_t *, int *) { abort(); }
static int esp_ota_mark_app_valid_cancel_rollback() { abort(); }
static int esp_ota_set_boot_partition(const esp_partition_t *) { abort(); }
static int esp_partition_read(const esp_partition_t *, uint32_t, void *, size_t) { abort(); }
static int esp_image_verify(int, const esp_partition_pos_t *, esp_image_metadata_t *) { abort(); }
static void esp_restart() { abort(); }
extern "C" int nvs_commit(uint32_t) { abort(); }
extern "C" int nvs_set_blob(uint32_t, const char *, const void *, size_t) { abort(); }
extern "C" int nvs_set_u64(uint32_t, const char *, uint64_t) { abort(); }
static void coffee_panic_record_set_candidate(const char *, const char *) { abort(); }
static uint64_t coffee_usb_ota_poc_main_boot_elapsed_us() { abort(); }
static const char coffee_release_payload_id[] = "";
struct InternalHeapSample { uint32_t free_bytes, largest_block; };
static InternalHeapSample internal_heap_sample() { abort(); }
static uint32_t storage_sample_stack() { return 4096; }
#include "data_plane_ota_state.inc.hpp"
#define fopen(path, mode) fopen(update_path(path).c_str(), mode)
#define remove(path) remove(update_path(path).c_str())
#define stat(path, out) stat(update_path(path).c_str(), out)
#define mkdir(path, mode) mkdir(update_path(path).c_str(), mode)
#define rename(src, dst) rename(update_path(src).c_str(), update_path(dst).c_str())
#include "usb_receiver.inc.hpp"
#undef rename
#undef mkdir
#undef stat
#undef remove
#undef fopen

namespace update_test {
static const std::string transaction(64, 'a'), release(64, 'b');
static const std::string image = "COFFEE_RELEASE_ID:" + release + std::string(9000, 'z');
static const char sha[] = "01e7f51057bedb790800422a50ce6e907cdf637ff22154371bdc972256903d83";
static uint32_t job;
static int reader = -1;
static std::thread sender;

static void stream(unsigned offset, unsigned n) {
    // Split the release marker across commands, overwrite the borrowed
    // prefix immediately and let the actual network task read the rest.
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    uint8_t prefix[5];
    memcpy(prefix, image.data() + offset, sizeof(prefix));
    // A batch can exceed the socket send buffer. Let storage consume it
    // while the peer writes, including across short writes.
    const int fd = pair[0];
    sender = std::thread([fd, offset, n] {
        for (size_t pos = sizeof(prefix); pos < n;) {
            const auto sent = write(fd, image.data() + offset + pos, n - pos);
            if (sent < 0 && errno == EINTR) continue;
            assert(sent > 0);
            pos += sent;
        }
        close(fd);
    });
    reader = pair[1];
    job = coffee_data_plane_ota_upload_stream(transaction.c_str(), offset, reader,
                                             prefix, sizeof(prefix), n);
    memset(prefix, 0, sizeof(prefix));
    assert(!coffee_data_plane_ota_upload_complete(transaction.c_str()));
}

static void turn(unsigned step) {
    if (step < 7) return;
    auto id = transaction.c_str();
    if (step > 7) {
        assert(!pending_update.job_id && job_status(job).state == 2);
        if (reader >= 0) {
            sender.join();
            assert(close(reader) == 0);
            reader = -1;
        }
    }
    const auto dir = update_path("/sd/coffee-ota");
    const auto base = dir + "/" + transaction;
    switch (step) {
    case 7:
        job = coffee_data_plane_ota_upload_begin(id, image.size(), sha, release.c_str());
        break;
    case 8:
        assert(!access((base + ".part").c_str(), F_OK));
        stream(0, 13);
        break;
    case 9:
        assert(resource_test::read(base + ".part") == image.substr(0, 13));
        stream(13, image.size() - 13);
        break;
    case 10:
        assert(resource_test::read(base + ".part") == image);
        assert(access((base + ".candidate").c_str(), F_OK) == -1 && errno == ENOENT);
        job = coffee_data_plane_ota_upload_complete(id);
        break;
    case 11:
        assert(resource_test::read(base + ".candidate") == image);
        job = coffee_data_plane_ota_candidate_restore(id, image.size(), sha, release.c_str());
        break;
    case 12: {
        coffee_ota_upload_status_t status = {};
        assert(coffee_data_plane_ota_status(id, &status));
        assert(status.state == kOtaStaged && status.received_bytes == image.size());
        assert(unlink((base + ".candidate").c_str()) == 0 && !rmdir(dir.c_str()));
        puts("PASS queued upload, durable publication and readback");
        return;
    }
    default: abort();
    }
    assert(job && job_status(job).state == 1 && pending_update.job_id == job);
}
} // namespace update_test
