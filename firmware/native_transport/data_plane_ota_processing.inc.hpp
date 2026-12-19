#include "usb_receiver.inc.hpp"

extern "C" __attribute__((noinline))
bool process_ota_command(ShotStorage &storage, bool mounted) {
    auto &files = storage.files;
    static_assert(sizeof(files.bytes) >= 2048, "update workspace");
    static_assert(offsetof(StorageFiles, bytes) % 4 == 0, "update workspace alignment");
    if (!s_ota_queue || xQueueReceive(s_ota_queue, &files.ota, 0) != pdTRUE)
        return false;
    coffee_receive_execute(&files.ota, mounted, files.bytes, files.capture);
    return true;
}
