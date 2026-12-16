# One native UART owner; imported MicroPython APIs only control/report it.
add_library(usermod_coffee_uart INTERFACE)

# Keep streaming gzip support local to MicroPython's DeflateIO translation
# unit. The ESP32 port compiles extmod sources after user modules are loaded.
if(NOT MICROPY_DIR OR NOT EXISTS "${MICROPY_DIR}/extmod/moddeflate.c")
    message(FATAL_ERROR "MicroPython extmod/moddeflate.c is required")
endif()
set_source_files_properties(
    "${MICROPY_DIR}/extmod/moddeflate.c"
    PROPERTIES COMPILE_DEFINITIONS "MICROPY_PY_DEFLATE_COMPRESS=1"
)

# Keep this optional owner small enough for the pinned CoreS3 app partition.
set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/coffee_uart.c
    ${CMAKE_CURRENT_LIST_DIR}/machine_profile.c
    ${CMAKE_CURRENT_LIST_DIR}/clock_sync.c
    ${CMAKE_CURRENT_LIST_DIR}/data_plane.cpp
    ${CMAKE_CURRENT_LIST_DIR}/startup_diagnostics.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shot_recorder.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shot_store.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shot_json.cpp
    ${CMAKE_CURRENT_LIST_DIR}/resource_history.cpp
    ${CMAKE_CURRENT_LIST_DIR}/coffee_sqlite_vfs.cpp
    ${CMAKE_CURRENT_LIST_DIR}/coffee_sqlite3.c
    ${CMAKE_CURRENT_LIST_DIR}/network_stream.cpp
    ${CMAKE_CURRENT_LIST_DIR}/coffee_usb.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_usb_bulk_read.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_release.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_release_payload.c
    ${CMAKE_CURRENT_LIST_DIR}/ota_transaction.c
    ${CMAKE_CURRENT_LIST_DIR}/ota_journal.c
    ${CMAKE_CURRENT_LIST_DIR}/ota_image_identity.c
    ${CMAKE_CURRENT_LIST_DIR}/usb_ota_poc.c
    ${CMAKE_CURRENT_LIST_DIR}/usb_ota_poc_nvs.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_ota_bootwatch.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_profile_metrics.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_panic_record.c
    ${CMAKE_CURRENT_LIST_DIR}/brew_runtime.c
    ${CMAKE_CURRENT_LIST_DIR}/release_asset.c
    PROPERTIES COMPILE_OPTIONS "-Os"
)

# Decode every admission branch with the same direct control flow
# used in the recovery image. No change to SQLite's compiler options.
set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/shot_store.cpp"
    APPEND PROPERTY COMPILE_OPTIONS "-fno-jump-tables" "-fno-tree-switch-conversion")

target_sources(usermod_coffee_uart INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/coffee_uart.c
    ${CMAKE_CURRENT_LIST_DIR}/machine_profile.c
    ${CMAKE_CURRENT_LIST_DIR}/clock_sync.c
    ${CMAKE_CURRENT_LIST_DIR}/data_plane.cpp
    ${CMAKE_CURRENT_LIST_DIR}/startup_diagnostics.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shot_recorder.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shot_store.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shot_json.cpp
    ${CMAKE_CURRENT_LIST_DIR}/resource_history.cpp
    ${CMAKE_CURRENT_LIST_DIR}/coffee_sqlite_vfs.cpp
    ${CMAKE_CURRENT_LIST_DIR}/coffee_sqlite3.c
    ${CMAKE_CURRENT_LIST_DIR}/network_stream.cpp
    ${CMAKE_CURRENT_LIST_DIR}/coffee_usb.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_usb_bulk_read.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_release.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_release_payload.c
    ${CMAKE_CURRENT_LIST_DIR}/ota_transaction.c
    ${CMAKE_CURRENT_LIST_DIR}/ota_journal.c
    ${CMAKE_CURRENT_LIST_DIR}/ota_image_identity.c
    ${CMAKE_CURRENT_LIST_DIR}/usb_ota_poc.c
    ${CMAKE_CURRENT_LIST_DIR}/usb_ota_poc_nvs.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_ota_bootwatch.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_profile_metrics.c
    ${CMAKE_CURRENT_LIST_DIR}/coffee_panic_record.c
    ${CMAKE_CURRENT_LIST_DIR}/brew_runtime.c
    ${CMAKE_CURRENT_LIST_DIR}/release_asset.c
)

# SQLite's target-independent engine configuration lives in
# coffee_sqlite3.c because each usermod consumer must compile it identically.

target_link_libraries(usermod_coffee_uart INTERFACE "${CMAKE_CURRENT_LIST_DIR}/libcoffee.a")

target_include_directories(usermod_coffee_uart INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}
    ${MICROPY_PORT_DIR}/components/m5unified/src
    ${MICROPY_PORT_DIR}/components/m5gfx/src
)

# One native scale owner uses the same IDF NimBLE component as the application;
# the Coffee board disables the competing MicroPython Bluetooth module.
add_library(usermod_coffee_ble INTERFACE)
set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/coffee_ble.c
    PROPERTIES COMPILE_OPTIONS "-Os"
)
target_sources(usermod_coffee_ble INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/coffee_ble.c
)
target_include_directories(usermod_coffee_ble INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}
)
idf_component_get_property(COFFEE_BT_COMPONENT_LIB bt COMPONENT_LIB)
idf_component_get_property(COFFEE_BT_COMPONENT_DIR bt COMPONENT_DIR)
if(NOT COFFEE_BT_COMPONENT_LIB)
    message(FATAL_ERROR "IDF NimBLE component bt is required for the Bookoo owner")
endif()
if(NOT TARGET ${COFFEE_BT_COMPONENT_LIB})
    message(FATAL_ERROR "IDF NimBLE component bt is required for the Bookoo owner")
endif()
target_link_libraries(usermod_coffee_ble INTERFACE ${COFFEE_BT_COMPONENT_LIB})
target_compile_options(usermod_coffee_ble INTERFACE -Os)

# This build-only diagnostic copies the pinned NimBLE ATT and GAP files into the
# CMake build tree, applies checked patches there, and swaps only those target
# sources. The IDF checkout itself stays untouched, so a default build cannot
# retain this diagnostic change from a previous build directory.
option(COFFEE_BLE_ATT_RX_DIAG
    "Enable bounded Bookoo ATT tracing and link diagnostics" OFF)
if(COFFEE_BLE_ATT_RX_DIAG)
    if(NOT COFFEE_BT_COMPONENT_DIR)
        message(FATAL_ERROR "IDF bt component source directory is unavailable")
    endif()
    set(COFFEE_NIMBLE_ATT_SERVER_SOURCE
        "${COFFEE_BT_COMPONENT_DIR}/host/nimble/nimble/nimble/host/src/ble_att_svr.c")
    set(COFFEE_NIMBLE_ATT_DISPATCH_SOURCE
        "${COFFEE_BT_COMPONENT_DIR}/host/nimble/nimble/nimble/host/src/ble_att.c")
    set(COFFEE_NIMBLE_ATT_CMD_SOURCE
        "${COFFEE_BT_COMPONENT_DIR}/host/nimble/nimble/nimble/host/src/ble_att_cmd.c")
    set(COFFEE_NIMBLE_GATTC_SOURCE
        "${COFFEE_BT_COMPONENT_DIR}/host/nimble/nimble/nimble/host/src/ble_gattc.c")
    set(COFFEE_NIMBLE_GAP_SOURCE
        "${COFFEE_BT_COMPONENT_DIR}/host/nimble/nimble/nimble/host/src/ble_gap.c")
    set(COFFEE_NIMBLE_ATT_SERVER_PATCH
        "${CMAKE_CURRENT_LIST_DIR}/nimble-att-rx-diagnostic.patch")
    set(COFFEE_NIMBLE_ATT_DISPATCH_PATCH
        "${CMAKE_CURRENT_LIST_DIR}/nimble-att-dispatch-diagnostic.patch")
    set(COFFEE_NIMBLE_ATT_TRACE_PATCH
        "${CMAKE_CURRENT_LIST_DIR}/nimble-att-trace-diagnostic.patch")
    if(NOT EXISTS "${COFFEE_NIMBLE_ATT_SERVER_SOURCE}" OR
       NOT EXISTS "${COFFEE_NIMBLE_ATT_DISPATCH_SOURCE}" OR
       NOT EXISTS "${COFFEE_NIMBLE_ATT_CMD_SOURCE}" OR
       NOT EXISTS "${COFFEE_NIMBLE_GATTC_SOURCE}" OR
       NOT EXISTS "${COFFEE_NIMBLE_GAP_SOURCE}" OR
       NOT EXISTS "${COFFEE_NIMBLE_ATT_SERVER_PATCH}" OR
       NOT EXISTS "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH}" OR
       NOT EXISTS "${COFFEE_NIMBLE_ATT_TRACE_PATCH}")
        message(FATAL_ERROR "Pinned NimBLE ATT receive diagnostic inputs are missing")
    endif()
    find_program(COFFEE_NIMBLE_GIT_EXECUTABLE git)
    if(NOT COFFEE_NIMBLE_GIT_EXECUTABLE)
        message(FATAL_ERROR "git is required for the pinned NimBLE diagnostic patch")
    endif()

    set(COFFEE_NIMBLE_ATT_PATCH_DIR
        "${CMAKE_BINARY_DIR}/coffee_nimble_att_rx_diag")
    set(COFFEE_NIMBLE_ATT_SERVER_PATCH_SOURCE
        "${COFFEE_NIMBLE_ATT_PATCH_DIR}/ble_att_svr.c")
    set(COFFEE_NIMBLE_ATT_DISPATCH_PATCH_SOURCE
        "${COFFEE_NIMBLE_ATT_PATCH_DIR}/ble_att.c")
    set(COFFEE_NIMBLE_ATT_CMD_PATCH_SOURCE
        "${COFFEE_NIMBLE_ATT_PATCH_DIR}/ble_att_cmd.c")
    set(COFFEE_NIMBLE_GATTC_PATCH_SOURCE
        "${COFFEE_NIMBLE_ATT_PATCH_DIR}/ble_gattc.c")
    set(COFFEE_NIMBLE_GAP_PATCH_SOURCE
        "${COFFEE_NIMBLE_ATT_PATCH_DIR}/ble_gap.c")
    file(MAKE_DIRECTORY "${COFFEE_NIMBLE_ATT_PATCH_DIR}")
    configure_file("${COFFEE_NIMBLE_ATT_SERVER_SOURCE}"
        "${COFFEE_NIMBLE_ATT_SERVER_PATCH_SOURCE}" COPYONLY)
    configure_file("${COFFEE_NIMBLE_ATT_DISPATCH_SOURCE}"
        "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_SOURCE}" COPYONLY)
    configure_file("${COFFEE_NIMBLE_ATT_CMD_SOURCE}"
        "${COFFEE_NIMBLE_ATT_CMD_PATCH_SOURCE}" COPYONLY)
    configure_file("${COFFEE_NIMBLE_GATTC_SOURCE}"
        "${COFFEE_NIMBLE_GATTC_PATCH_SOURCE}" COPYONLY)
    configure_file("${COFFEE_NIMBLE_GAP_SOURCE}"
        "${COFFEE_NIMBLE_GAP_PATCH_SOURCE}" COPYONLY)

    file(READ "${COFFEE_NIMBLE_ATT_SERVER_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_SERVER_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_SERVER_SOURCE_TEXT}"
        "coffee_ble_diag_att_notify_rx" COFFEE_NIMBLE_ATT_SERVER_PATCHED)
    if(COFFEE_NIMBLE_ATT_SERVER_PATCHED EQUAL -1)
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env
                "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
                "${COFFEE_NIMBLE_GIT_EXECUTABLE}" -C
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply --check
                "${COFFEE_NIMBLE_ATT_SERVER_PATCH}"
            RESULT_VARIABLE COFFEE_NIMBLE_ATT_PATCH_CHECK
            ERROR_VARIABLE COFFEE_NIMBLE_ATT_PATCH_ERROR)
        if(NOT COFFEE_NIMBLE_ATT_PATCH_CHECK EQUAL 0)
            message(FATAL_ERROR
                "Pinned NimBLE ATT diagnostic patch does not apply: ${COFFEE_NIMBLE_ATT_PATCH_ERROR}")
        endif()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env
                "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
                "${COFFEE_NIMBLE_GIT_EXECUTABLE}" -C
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply
                "${COFFEE_NIMBLE_ATT_SERVER_PATCH}"
            RESULT_VARIABLE COFFEE_NIMBLE_ATT_PATCH_RESULT
            ERROR_VARIABLE COFFEE_NIMBLE_ATT_PATCH_ERROR)
        if(NOT COFFEE_NIMBLE_ATT_PATCH_RESULT EQUAL 0)
            message(FATAL_ERROR
                "Could not apply pinned NimBLE ATT diagnostic patch: ${COFFEE_NIMBLE_ATT_PATCH_ERROR}")
        endif()
    endif()

    file(READ "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_TEXT}"
        "coffee_ble_diag_att_dispatch" COFFEE_NIMBLE_ATT_DISPATCH_PATCHED)
    if(COFFEE_NIMBLE_ATT_DISPATCH_PATCHED EQUAL -1)
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env
                "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
                "${COFFEE_NIMBLE_GIT_EXECUTABLE}" -C
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply --check
                "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH}"
            RESULT_VARIABLE COFFEE_NIMBLE_ATT_DISPATCH_PATCH_CHECK
            ERROR_VARIABLE COFFEE_NIMBLE_ATT_DISPATCH_PATCH_ERROR)
        if(NOT COFFEE_NIMBLE_ATT_DISPATCH_PATCH_CHECK EQUAL 0)
            message(FATAL_ERROR
                "Pinned NimBLE ATT dispatch diagnostic patch does not apply: ${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_ERROR}")
        endif()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env
                "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
                "${COFFEE_NIMBLE_GIT_EXECUTABLE}" -C
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply
                "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH}"
            RESULT_VARIABLE COFFEE_NIMBLE_ATT_DISPATCH_PATCH_RESULT
            ERROR_VARIABLE COFFEE_NIMBLE_ATT_DISPATCH_PATCH_ERROR)
        if(NOT COFFEE_NIMBLE_ATT_DISPATCH_PATCH_RESULT EQUAL 0)
            message(FATAL_ERROR
                "Could not apply pinned NimBLE ATT dispatch diagnostic patch: ${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_ERROR}")
        endif()
    endif()
    file(READ "${COFFEE_NIMBLE_ATT_SERVER_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_SERVER_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_SERVER_SOURCE_TEXT}"
        "coffee_ble_diag_att_notify_rx" COFFEE_NIMBLE_ATT_SERVER_PATCHED)
    file(READ "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_TEXT}"
        "coffee_ble_diag_att_dispatch" COFFEE_NIMBLE_ATT_DISPATCH_PATCHED)
    if(COFFEE_NIMBLE_ATT_SERVER_PATCHED EQUAL -1 OR
       COFFEE_NIMBLE_ATT_DISPATCH_PATCHED EQUAL -1)
        message(FATAL_ERROR "Pinned NimBLE ATT diagnostic sources are not patched")
    endif()

    file(READ "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_TRACE_RX_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_TRACE_RX_SOURCE_TEXT}"
        "coffee_ble_diag_att_trace_rx(" COFFEE_NIMBLE_ATT_TRACE_RX_PATCHED)
    file(READ "${COFFEE_NIMBLE_ATT_CMD_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_TRACE_TX_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_TRACE_TX_SOURCE_TEXT}"
        "coffee_ble_diag_att_trace_tx(" COFFEE_NIMBLE_ATT_TRACE_TX_PATCHED)
    file(READ "${COFFEE_NIMBLE_GATTC_PATCH_SOURCE}"
        COFFEE_NIMBLE_GATTC_TRACE_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_GATTC_TRACE_SOURCE_TEXT}"
        "coffee_ble_diag_gattc_terminate(" COFFEE_NIMBLE_GATTC_TRACE_PATCHED)
    file(READ "${COFFEE_NIMBLE_GAP_PATCH_SOURCE}"
        COFFEE_NIMBLE_GAP_TRACE_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_GAP_TRACE_SOURCE_TEXT}"
        "coffee_ble_diag_att_trace_connection_birth(conn->bhc_handle,"
        COFFEE_NIMBLE_GAP_TRACE_PATCHED)
    if(COFFEE_NIMBLE_ATT_TRACE_RX_PATCHED EQUAL -1 AND
       COFFEE_NIMBLE_ATT_TRACE_TX_PATCHED EQUAL -1 AND
       COFFEE_NIMBLE_GATTC_TRACE_PATCHED EQUAL -1 AND
       COFFEE_NIMBLE_GAP_TRACE_PATCHED EQUAL -1)
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env
                "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
                "${COFFEE_NIMBLE_GIT_EXECUTABLE}" -C
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply --check
                "${COFFEE_NIMBLE_ATT_TRACE_PATCH}"
            RESULT_VARIABLE COFFEE_NIMBLE_ATT_TRACE_PATCH_CHECK
            ERROR_VARIABLE COFFEE_NIMBLE_ATT_TRACE_PATCH_ERROR)
        if(NOT COFFEE_NIMBLE_ATT_TRACE_PATCH_CHECK EQUAL 0)
            message(FATAL_ERROR
                "Pinned NimBLE ATT trace patch does not apply: ${COFFEE_NIMBLE_ATT_TRACE_PATCH_ERROR}")
        endif()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env
                "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
                "${COFFEE_NIMBLE_GIT_EXECUTABLE}" -C
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply
                "${COFFEE_NIMBLE_ATT_TRACE_PATCH}"
            RESULT_VARIABLE COFFEE_NIMBLE_ATT_TRACE_PATCH_RESULT
            ERROR_VARIABLE COFFEE_NIMBLE_ATT_TRACE_PATCH_ERROR)
        if(NOT COFFEE_NIMBLE_ATT_TRACE_PATCH_RESULT EQUAL 0)
            message(FATAL_ERROR
                "Could not apply pinned NimBLE ATT trace patch: ${COFFEE_NIMBLE_ATT_TRACE_PATCH_ERROR}")
        endif()
    elseif(NOT COFFEE_NIMBLE_ATT_TRACE_RX_PATCHED EQUAL 0 OR
           NOT COFFEE_NIMBLE_ATT_TRACE_TX_PATCHED EQUAL 0 OR
           NOT COFFEE_NIMBLE_GATTC_TRACE_PATCHED EQUAL 0 OR
           NOT COFFEE_NIMBLE_GAP_TRACE_PATCHED EQUAL 0)
        message(FATAL_ERROR "Pinned NimBLE ATT trace sources are partially patched")
    endif()
    file(READ "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_TRACE_RX_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_TRACE_RX_SOURCE_TEXT}"
        "coffee_ble_diag_att_trace_rx(" COFFEE_NIMBLE_ATT_TRACE_RX_PATCHED)
    file(READ "${COFFEE_NIMBLE_ATT_CMD_PATCH_SOURCE}"
        COFFEE_NIMBLE_ATT_TRACE_TX_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_ATT_TRACE_TX_SOURCE_TEXT}"
        "coffee_ble_diag_att_trace_tx(" COFFEE_NIMBLE_ATT_TRACE_TX_PATCHED)
    file(READ "${COFFEE_NIMBLE_GATTC_PATCH_SOURCE}"
        COFFEE_NIMBLE_GATTC_TRACE_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_GATTC_TRACE_SOURCE_TEXT}"
        "coffee_ble_diag_gattc_terminate(" COFFEE_NIMBLE_GATTC_TRACE_PATCHED)
    file(READ "${COFFEE_NIMBLE_GAP_PATCH_SOURCE}"
        COFFEE_NIMBLE_GAP_TRACE_SOURCE_TEXT)
    string(FIND "${COFFEE_NIMBLE_GAP_TRACE_SOURCE_TEXT}"
        "coffee_ble_diag_att_trace_connection_birth(conn->bhc_handle,"
        COFFEE_NIMBLE_GAP_TRACE_PATCHED)
    if(COFFEE_NIMBLE_ATT_TRACE_RX_PATCHED EQUAL -1 OR
       COFFEE_NIMBLE_ATT_TRACE_TX_PATCHED EQUAL -1 OR
       COFFEE_NIMBLE_GATTC_TRACE_PATCHED EQUAL -1 OR
       COFFEE_NIMBLE_GAP_TRACE_PATCHED EQUAL -1)
        message(FATAL_ERROR "Pinned NimBLE ATT/GAP trace sources are not patched")
    endif()

    get_target_property(COFFEE_BT_SOURCES
        ${COFFEE_BT_COMPONENT_LIB} SOURCES)
    if(NOT COFFEE_BT_SOURCES)
        message(FATAL_ERROR "IDF NimBLE component has no source list")
    endif()
    set(COFFEE_BT_PATCHED_SOURCES)
    set(COFFEE_NIMBLE_ATT_SERVER_SOURCE_REPLACED FALSE)
    set(COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_REPLACED FALSE)
    set(COFFEE_NIMBLE_ATT_CMD_SOURCE_REPLACED FALSE)
    set(COFFEE_NIMBLE_GATTC_SOURCE_REPLACED FALSE)
    set(COFFEE_NIMBLE_GAP_SOURCE_REPLACED FALSE)
    foreach(COFFEE_BT_SOURCE IN LISTS COFFEE_BT_SOURCES)
        get_filename_component(COFFEE_BT_SOURCE_ABSOLUTE
            "${COFFEE_BT_SOURCE}" ABSOLUTE
            BASE_DIR "${COFFEE_BT_COMPONENT_DIR}")
        if(COFFEE_BT_SOURCE_ABSOLUTE STREQUAL COFFEE_NIMBLE_ATT_SERVER_SOURCE)
            list(APPEND COFFEE_BT_PATCHED_SOURCES
                "${COFFEE_NIMBLE_ATT_SERVER_PATCH_SOURCE}")
            set(COFFEE_NIMBLE_ATT_SERVER_SOURCE_REPLACED TRUE)
        elseif(COFFEE_BT_SOURCE_ABSOLUTE STREQUAL
               COFFEE_NIMBLE_ATT_DISPATCH_SOURCE)
            list(APPEND COFFEE_BT_PATCHED_SOURCES
                "${COFFEE_NIMBLE_ATT_DISPATCH_PATCH_SOURCE}")
            set(COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_REPLACED TRUE)
        elseif(COFFEE_BT_SOURCE_ABSOLUTE STREQUAL COFFEE_NIMBLE_ATT_CMD_SOURCE)
            list(APPEND COFFEE_BT_PATCHED_SOURCES
                "${COFFEE_NIMBLE_ATT_CMD_PATCH_SOURCE}")
            set(COFFEE_NIMBLE_ATT_CMD_SOURCE_REPLACED TRUE)
        elseif(COFFEE_BT_SOURCE_ABSOLUTE STREQUAL COFFEE_NIMBLE_GATTC_SOURCE)
            list(APPEND COFFEE_BT_PATCHED_SOURCES
                "${COFFEE_NIMBLE_GATTC_PATCH_SOURCE}")
            set(COFFEE_NIMBLE_GATTC_SOURCE_REPLACED TRUE)
        elseif(COFFEE_BT_SOURCE_ABSOLUTE STREQUAL COFFEE_NIMBLE_GAP_SOURCE)
            list(APPEND COFFEE_BT_PATCHED_SOURCES
                "${COFFEE_NIMBLE_GAP_PATCH_SOURCE}")
            set(COFFEE_NIMBLE_GAP_SOURCE_REPLACED TRUE)
        else()
            list(APPEND COFFEE_BT_PATCHED_SOURCES "${COFFEE_BT_SOURCE}")
        endif()
    endforeach()
    if(NOT COFFEE_NIMBLE_ATT_SERVER_SOURCE_REPLACED OR
       NOT COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_REPLACED OR
       NOT COFFEE_NIMBLE_ATT_CMD_SOURCE_REPLACED OR
       NOT COFFEE_NIMBLE_GATTC_SOURCE_REPLACED OR
       NOT COFFEE_NIMBLE_GAP_SOURCE_REPLACED)
        message(FATAL_ERROR
            "Could not replace all pinned NimBLE ATT/GAP diagnostic source files")
    endif()
    set_property(TARGET ${COFFEE_BT_COMPONENT_LIB} PROPERTY SOURCES
        "${COFFEE_BT_PATCHED_SOURCES}")
    target_include_directories(${COFFEE_BT_COMPONENT_LIB} PRIVATE
        "${COFFEE_BT_COMPONENT_DIR}/host/nimble/nimble/nimble/host/src")
    target_compile_definitions(${COFFEE_BT_COMPONENT_LIB} PRIVATE
        COFFEE_BLE_ATT_RX_DIAG=1)
    target_compile_definitions(usermod_coffee_ble INTERFACE
        COFFEE_BLE_ATT_RX_DIAG=1)
    set_source_files_properties(
        ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_att_diag.c
        ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_att_trace.c
        ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_link_diag.c
        PROPERTIES COMPILE_OPTIONS "-Os")
    target_sources(usermod_coffee_ble INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_att_diag.c
        ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_att_trace.c
        ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_link_diag.c)
    message(STATUS "Enabled bounded Bookoo ATT trace and link diagnostics")
else()
    message(STATUS "Bookoo ATT trace and link diagnostics disabled")
endif()

target_link_libraries(usermod INTERFACE usermod_coffee_uart usermod_coffee_ble)

# The pump DimmerLink owner uses ESP-IDF's dedicated I2C_NUM_0 master bus for
# Port A. CoreS3 internal M5.In_I2C continues to own its separate I2C_NUM_1 bus.
idf_component_get_property(COFFEE_I2C_COMPONENT_LIB
    esp_driver_i2c COMPONENT_LIB)
if(NOT COFFEE_I2C_COMPONENT_LIB)
    message(FATAL_ERROR "ESP-IDF esp_driver_i2c component is required for DimmerLink I2C")
endif()
if(NOT TARGET ${COFFEE_I2C_COMPONENT_LIB})
    message(FATAL_ERROR "ESP-IDF esp_driver_i2c component is required for DimmerLink I2C")
endif()
target_link_libraries(usermod_coffee_uart INTERFACE
    ${COFFEE_I2C_COMPONENT_LIB})

# These transfer functions run on small real-time stacks. They return
# errors to their owners, which already record faults. Do not enter the
# replaceable vprintf hook on timeout, or ROM printf on the RTC warning
# path in the PM lock. Keep error reporting elsewhere in IDF unchanged.
function(coffee_driver_logging component source level)
    idf_component_get_property(lib ${component} COMPONENT_LIB)
    idf_component_get_property(dir ${component} COMPONENT_DIR)
    if(NOT EXISTS "${dir}/${source}")
        message(FATAL_ERROR "Missing pinned driver ${component}/${source}")
    endif()
    set_property(SOURCE "${dir}/${source}" TARGET_DIRECTORY ${lib}
        APPEND PROPERTY COMPILE_DEFINITIONS "LOG_LOCAL_LEVEL=${level}")
endfunction()
coffee_driver_logging(esp_driver_i2c i2c_master.c 0)
coffee_driver_logging(esp_driver_i2c i2c_common.c 0)
coffee_driver_logging(esp_driver_gpio src/rtc_io.c 0)
idf_component_get_property(coffee_i2c_dir esp_driver_i2c COMPONENT_DIR)
set_property(SOURCE "${coffee_i2c_dir}/i2c_common.c" TARGET_DIRECTORY ${COFFEE_I2C_COMPONENT_LIB}
    APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_CURRENT_LIST_DIR}/i2c_lock_name.h")

# NVS may check flash protection and load the partition list while
# persisting the selected dimmer interface. Retain the error returns and
# keep the MicroPython-configurable logger off the pump task's stack.
coffee_driver_logging(spi_flash spi_flash_chip_generic.c 0)
coffee_driver_logging(spi_flash spi_flash_chip_winbond.c 0)
coffee_driver_logging(spi_flash flash_mmap.c 0)
coffee_driver_logging(esp_mm esp_mmu_map.c 0)
coffee_driver_logging(esp_partition partition.c 0)
coffee_driver_logging(esp_driver_uart src/uart.c 0)
# M5 speaker startup and cleanup enter both I2S and GDMA on the display
# stack. Keep the error results and skip synchronous vprintf here too.
coffee_driver_logging(esp_driver_i2s i2s_common.c 0)
coffee_driver_logging(esp_driver_i2s i2s_std.c 0)
coffee_driver_logging(esp_driver_i2s i2s_platform.c 0)
coffee_driver_logging(esp_hw_support dma/gdma.c 0)
# uart_driver_install and teardown enter these same error paths before
# returning a status to the supervisor. Keep the unbounded logger off
# its stack even for a failed pin, clock or interrupt reservation.
coffee_driver_logging(esp_driver_gpio src/gpio.c 0)
coffee_driver_logging(esp_hw_support intr_alloc.c 0)
coffee_driver_logging(esp_hw_support port/esp32s3/esp_clk_tree.c 0)
coffee_driver_logging(hal esp32s3/clk_tree_hal.c 0)
coffee_driver_logging(esp_hw_support port/esp32s3/rtc_clk.c 1)
# The CoreS3 touch bus timeout already returns an error. Do not enter
# the general log formatter on the touch stack.
coffee_driver_logging(m5gfx src/lgfx/v1/platforms/esp32/common.cpp 1)
# Keep the DMA failure flag and drop/retry behavior, without invoking
# the global formatter from the LCD driver's low-memory path.
coffee_driver_logging(m5gfx src/lgfx/v1/panel/Panel_Device.cpp 1)
# Follow storage operations through FAT, card commands and the SPI bus.
# A partial write or failed sector still returns its error to the owner.
# Keep the replaceable formatter and CRC hex dump off that call stack.
foreach(unit vfs/vfs_fat vfs/vfs_fat_sdmmc diskio/diskio_sdmmc)
    coffee_driver_logging(fatfs ${unit}.c 0)
endforeach()
foreach(unit cmd common io mmc sd)
    coffee_driver_logging(sdmmc sdmmc_${unit}.c 0)
endforeach()
foreach(unit host transaction)
    coffee_driver_logging(esp_driver_sdspi src/sdspi_${unit}.c 0)
endforeach()
foreach(unit common master)
    coffee_driver_logging(esp_driver_spi src/gpspi/spi_${unit}.c 0)
endforeach()
coffee_driver_logging(esp_hw_support spi_bus_lock.c 0)
coffee_driver_logging(esp_hw_support spi_share_hw_ctrl.c 0)
coffee_driver_logging(esp_mm esp_cache_msync.c 0)
# Both IDF SHA units belong to the nested mbedcrypto target. Allocation
# and DMA errors continue to fail the OTA hash or verification operation.
idf_component_get_property(coffee_mbed_dir mbedtls COMPONENT_DIR)
foreach(unit sha/core/sha crypto_shared_gdma/esp_crypto_shared_gdma)
    set_property(SOURCE "${coffee_mbed_dir}/port/${unit}.c" TARGET_DIRECTORY mbedcrypto
        APPEND PROPERTY COMPILE_DEFINITIONS "LOG_LOCAL_LEVEL=0")
endforeach()
include("${CMAKE_CURRENT_LIST_DIR}/fat_path.cmake")

# Keep synchronous scan, connection and ATT failures on a bounded stack.
# The scale manager still receives the operation result and HCI/ATT status.
set(COFFEE_HS_SRC host/nimble/nimble/nimble/host/src)
coffee_driver_logging(bt ${COFFEE_HS_SRC}/ble_att_clt.c 0)
coffee_driver_logging(bt ${COFFEE_HS_SRC}/ble_uuid.c 0)
coffee_driver_logging(bt ${COFFEE_HS_SRC}/ble_l2cap.c 0)
foreach(unit ble_hs_hci ble_hs_hci_cmd ble_hs_id ble_hs_pvcy ble_gatts
        ble_sm ble_hs_stop ble_hs_conn ble_l2cap_sig ble_hs)
    coffee_driver_logging(bt ${COFFEE_HS_SRC}/${unit}.c 0)
endforeach()
coffee_driver_logging(bt host/nimble/nimble/porting/nimble/src/os_mbuf.c 0)
coffee_driver_logging(bt host/nimble/nimble/porting/nimble/src/nimble_port.c 0)
coffee_driver_logging(bt controller/esp32c3/bt.c 0)
coffee_driver_logging(bt host/nimble/nimble/porting/npl/freertos/src/npl_os_freertos.c 1)
if(COFFEE_BLE_ATT_RX_DIAG)
    set(COFFEE_GAP_UNIT "${COFFEE_NIMBLE_GAP_PATCH_SOURCE}")
    set(COFFEE_GATTC_UNIT "${COFFEE_NIMBLE_GATTC_PATCH_SOURCE}")
    set(COFFEE_ATT_SERVER_UNIT "${COFFEE_NIMBLE_ATT_SERVER_PATCH_SOURCE}")
else()
    set(COFFEE_GAP_UNIT "${COFFEE_BT_COMPONENT_DIR}/${COFFEE_HS_SRC}/ble_gap.c")
    set(COFFEE_GATTC_UNIT "${COFFEE_BT_COMPONENT_DIR}/${COFFEE_HS_SRC}/ble_gattc.c")
    set(COFFEE_ATT_SERVER_UNIT "${COFFEE_BT_COMPONENT_DIR}/${COFFEE_HS_SRC}/ble_att_svr.c")
endif()
file(READ "${COFFEE_GATTC_UNIT}" coffee_gattc)
string(REGEX MATCHALL "ble_uuid_to_str" coffee_uuid_calls "${coffee_gattc}")
if(NOT coffee_uuid_calls STREQUAL "ble_uuid_to_str" OR
   NOT coffee_gattc MATCHES "ble_uuid_to_str[(]uuid, buf[)]")
    message(FATAL_ERROR "Unexpected NimBLE UUID formatting site")
endif()
set_property(SOURCE "${COFFEE_GATTC_UNIT}" "${COFFEE_GAP_UNIT}" "${COFFEE_ATT_SERVER_UNIT}"
    TARGET_DIRECTORY ${COFFEE_BT_COMPONENT_LIB}
    APPEND PROPERTY COMPILE_DEFINITIONS "LOG_LOCAL_LEVEL=0")
set_property(SOURCE "${COFFEE_GATTC_UNIT}" TARGET_DIRECTORY ${COFFEE_BT_COMPONENT_LIB}
    APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_CURRENT_LIST_DIR}/nimble_gatt_log.h")

# Radio bring-up can call these drivers synchronously, including their
# failure/abort arms. Preserve status and abort delivery on those arms.
foreach(unit sleep_modes adc_share_hw_ctrl periph_ctrl sar_periph_ctrl_common
        port/esp32s3/sar_periph_ctrl)
    coffee_driver_logging(esp_hw_support ${unit}.c 0)
endforeach()
coffee_driver_logging(esp_phy src/phy_common.c 0)
idf_component_get_property(coffee_phy_lib esp_phy COMPONENT_LIB)
idf_component_get_property(coffee_phy_dir esp_phy COMPONENT_DIR)
function(coffee_phy_log unit)
    coffee_driver_logging(esp_phy src/${unit}.c 0)
    set(path "${coffee_phy_dir}/src/${unit}.c")
    file(READ "${path}" phy_text)
    if(unit STREQUAL "phy_init")
        set(formatter "get_phy_version_str")
        set(site "char * phy_version = get_phy_version_str()")
    else()
        set(formatter "vsnprintf")
        set(site "int len = vsnprintf(temp, sizeof(temp) - 1, format, arg)")
    endif()
    string(REGEX MATCHALL "${formatter}" found "${phy_text}")
    string(FIND "${phy_text}" "${site}" matched)
    if(NOT found STREQUAL formatter OR matched LESS 0)
        message(FATAL_ERROR "Unexpected PHY log formatting in ${unit}")
    endif()
    set_property(SOURCE "${path}" TARGET_DIRECTORY ${coffee_phy_lib}
        APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_CURRENT_LIST_DIR}/phy_log.h")
    string(TOUPPER "${unit}" source_name)
    set_property(SOURCE "${path}" TARGET_DIRECTORY ${coffee_phy_lib}
        APPEND PROPERTY COMPILE_DEFINITIONS "COFFEE_LOG_${source_name}=1")
endfunction()
coffee_phy_log(phy_init)
coffee_phy_log(lib_printf)

idf_component_get_property(coffee_wifi_lib esp_wifi COMPONENT_LIB)
idf_component_get_property(coffee_wifi_dir esp_wifi COMPONENT_DIR)
set(coffee_wifi_adapter "${coffee_wifi_dir}/esp32s3/esp_adapter.c")
file(READ "${coffee_wifi_adapter}" coffee_wifi_text)
string(REGEX MATCHALL "esp_log_writev?" coffee_wifi_logs "${coffee_wifi_text}")
if(NOT coffee_wifi_logs STREQUAL "esp_log_write;esp_log_writev")
    message(FATAL_ERROR "Unexpected Wi-Fi driver logging callbacks")
endif()
set_property(SOURCE "${coffee_wifi_adapter}" TARGET_DIRECTORY ${coffee_wifi_lib}
    APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_CURRENT_LIST_DIR}/wifi_coex_log.h")

# coffee_usb.c includes MicroPython's shared TinyUSB CDC interface. The usermod
# sources are also compiled through M5Unified, so propagate the component's
# public TinyUSB headers to both consumers.
idf_component_get_property(COFFEE_TINYUSB_COMPONENT_DIR
    espressif__tinyusb COMPONENT_DIR)
if(NOT COFFEE_TINYUSB_COMPONENT_DIR OR
   NOT EXISTS "${COFFEE_TINYUSB_COMPONENT_DIR}/src/tusb.h")
    message(FATAL_ERROR "pinned espressif/tinyusb component is not available")
endif()
target_include_directories(usermod_coffee_uart INTERFACE
    "${COFFEE_TINYUSB_COMPONENT_DIR}/src")

# The final MicroPython target compiles flattened usermod sources directly,
# while IDF also compiles the same module through component consumers. Keep
# these target options transitive across both paths for Xtensa literal reach.
target_compile_options(usermod_coffee_uart INTERFACE
    -ffunction-sections
    -fdata-sections
    -mtext-section-literals
    -Os
)
target_compile_options(usermod INTERFACE
    # Keep frame metadata in the ELF for the release stack checks. The
    # upstream port also builds these objects directly on the final target.
    -g
    -ffunction-sections
    -fdata-sections
    -mtext-section-literals
    -Os
)
