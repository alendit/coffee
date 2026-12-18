idf_component_register(
    SRCS "recovery_main.c"
         "recovery_image_verifier.c"
         "recovery_platform.c"
         "../../native_transport/ota_image_identity.c"
         "../../native_transport/ota_transaction.c"
         "../../native_transport/ota_journal.c"
         "../../native_transport/usb_ota_poc_nvs.c"
         "../../native_transport/coffee_panic_record.c"
    INCLUDE_DIRS "." "../../native_transport"
    REQUIRES app_update bootloader_support driver esp_driver_i2c
             esp_driver_usb_serial_jtag esp_partition fatfs mbedtls sdmmc
             spi_flash vfs nvs_flash esp_system
    PRIV_REQUIRES esp_timer
    # The Rust archive follows this component. Include driver objects
    # referenced only from Rust and let section GC discard unused code.
    WHOLE_ARCHIVE
)

# Keep dispatch branches explicit for the linked stack verifier.
target_compile_options(${COMPONENT_LIB} PRIVATE -fno-jump-tables -fno-tree-switch-conversion)
include("${CMAKE_CURRENT_LIST_DIR}/../../native_transport/fat_path.cmake")

# Route just the recovery logger to the pinned integer/string formatter
# on the same ROM USB Serial/JTAG console. This avoids re-entering the
# VFS and stdio from driver failures.
idf_component_get_property(log_lib log COMPONENT_LIB)
idf_component_get_property(log_dir log COMPONENT_DIR)
set_property(SOURCE "${log_dir}/src/os/log_write.c" TARGET_DIRECTORY ${log_lib}
    APPEND PROPERTY COMPILE_DEFINITIONS "vprintf=esp_rom_vprintf")

# Use the same OTA implementation as the stamped main image.
target_link_libraries(${COMPONENT_LIB} PRIVATE "${COFFEE_RUST_ARCHIVE}")
