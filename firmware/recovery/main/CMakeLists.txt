idf_component_register(
    SRCS "recovery_main.c"
         "recovery_image_verifier.c"
         "recovery_platform.c"
         "../../native_transport/ota_image_identity.c"
         "../../native_transport/ota_transaction.c"
         "../../native_transport/ota_journal.c"
         "../../native_transport/usb_ota_poc.c"
         "../../native_transport/usb_ota_poc_nvs.c"
         "../../native_transport/coffee_panic_record.c"
    INCLUDE_DIRS "." "../../native_transport"
    REQUIRES app_update bootloader_support driver esp_driver_i2c
             esp_driver_usb_serial_jtag esp_partition fatfs mbedtls sdmmc
             spi_flash vfs nvs_flash esp_system
    PRIV_REQUIRES esp_timer
)

# Link the exact planner archive already built for this stamped main image.
target_link_libraries(${COMPONENT_LIB} PRIVATE "${COFFEE_RUST_ARCHIVE}")
