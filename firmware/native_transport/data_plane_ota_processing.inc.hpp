#include "usb_receiver.inc.hpp"

__attribute__((noinline))
void process_ota_command(const OtaCommand &command, bool mounted,
        StorageFiles &files) {
    static_assert(sizeof(files.bytes) >= 2048, "update workspace");
    static_assert(offsetof(StorageFiles, bytes) % 4 == 0, "update workspace alignment");
    coffee_receive_execute(&command, mounted, files.bytes);
}
