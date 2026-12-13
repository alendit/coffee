set(IDF_TARGET esp32s3)
# M5GFX selects its platform during MicroPython's separate QSTR pass too.
list(APPEND MICROPY_DEF_BOARD ESP_PLATFORM=1)
set(SDKCONFIG_DEFAULTS
    boards/sdkconfig.base
    boards/sdkconfig.ble
    boards/sdkconfig.240mhz
    boards/sdkconfig.spiram_sx
    ${MICROPY_BOARD_DIR}/sdkconfig.board
)
