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
    ${CMAKE_CURRENT_LIST_DIR}/clock_sync.c
    ${CMAKE_CURRENT_LIST_DIR}/temperature_learning.c
    ${CMAKE_CURRENT_LIST_DIR}/transport_core.c
    ${CMAKE_CURRENT_LIST_DIR}/control_core.c
    ${CMAKE_CURRENT_LIST_DIR}/data_plane.cpp
    ${CMAKE_CURRENT_LIST_DIR}/brew_pump_decision.cpp
    ${CMAKE_CURRENT_LIST_DIR}/pressure_sensor.c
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
    ${CMAKE_CURRENT_LIST_DIR}/brew_output_stop_decision.cpp
    ${CMAKE_CURRENT_LIST_DIR}/brew_module.c
    ${CMAKE_CURRENT_LIST_DIR}/native_module_loader.c
    ${CMAKE_CURRENT_LIST_DIR}/release_asset.c
    ${CMAKE_CURRENT_LIST_DIR}/brew_elf_check.c
    PROPERTIES COMPILE_OPTIONS "-Os"
)

target_sources(usermod_coffee_uart INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/coffee_uart.c
    ${CMAKE_CURRENT_LIST_DIR}/clock_sync.c
    ${CMAKE_CURRENT_LIST_DIR}/temperature_learning.c
    ${CMAKE_CURRENT_LIST_DIR}/transport_core.c
    ${CMAKE_CURRENT_LIST_DIR}/control_core.c
    ${CMAKE_CURRENT_LIST_DIR}/data_plane.cpp
    ${CMAKE_CURRENT_LIST_DIR}/brew_pump_decision.cpp
    ${CMAKE_CURRENT_LIST_DIR}/pressure_sensor.c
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
    ${CMAKE_CURRENT_LIST_DIR}/brew_output_stop_decision.cpp
    ${CMAKE_CURRENT_LIST_DIR}/brew_module.c
    ${CMAKE_CURRENT_LIST_DIR}/native_module_loader.c
    ${CMAKE_CURRENT_LIST_DIR}/release_asset.c
    ${CMAKE_CURRENT_LIST_DIR}/brew_elf_check.c
)

# SQLite's target-independent engine configuration lives in
# coffee_sqlite3.c because each usermod consumer must compile it identically.

get_filename_component(COFFEE_M5STACK_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

target_include_directories(usermod_coffee_uart INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}
    ${COFFEE_M5STACK_ROOT}/components/M5Unified/M5Unified/src
    ${COFFEE_M5STACK_ROOT}/components/M5Unified/M5GFX/src
    ${COFFEE_M5STACK_ROOT}/components/M5Unified/LGFX_Fonts/src
)

# One native scale owner uses the same IDF NimBLE component as the application;
# the Coffee board disables the competing MicroPython Bluetooth module.
add_library(usermod_coffee_ble INTERFACE)
set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/coffee_ble.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_timer.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_gatt.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_lifecycle.c
    PROPERTIES COMPILE_OPTIONS "-Os"
)
target_sources(usermod_coffee_ble INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/coffee_ble.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_timer.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_gatt.c
    ${CMAKE_CURRENT_LIST_DIR}/bookoo_scale_lifecycle.c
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
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply --check --unidiff-zero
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
                "${COFFEE_NIMBLE_ATT_PATCH_DIR}" apply --unidiff-zero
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

# Component Manager names this managed component espressif__elf_loader. Query
# its resolved component properties so both flattened MicroPython and the
# M5Unified usermod consumer receive the include root and link library.
idf_component_get_property(COFFEE_ELF_LOADER_COMPONENT_DIR
    espressif__elf_loader COMPONENT_DIR)
idf_component_get_property(COFFEE_ELF_LOADER_COMPONENT_LIB
    espressif__elf_loader COMPONENT_LIB)
if(NOT COFFEE_ELF_LOADER_COMPONENT_DIR OR
   NOT COFFEE_ELF_LOADER_COMPONENT_LIB)
    message(FATAL_ERROR "pinned espressif/elf_loader component is not available")
endif()
if(NOT TARGET ${COFFEE_ELF_LOADER_COMPONENT_LIB})
    message(FATAL_ERROR "pinned espressif/elf_loader link target is not available")
endif()

# elf_loader 1.3.5 remaps its entry point and relocation targets for PSRAM
# cache-offset execution, but its .dynsym table stores the data alias directly.
# dlsym then returns a non-executable address. Compile only a build-local patched
# copy of esp_elf.c, leaving Component Manager's mutable source untouched.
set(COFFEE_ELF_LOADER_SOURCE
    "${COFFEE_ELF_LOADER_COMPONENT_DIR}/src/esp_elf.c")
set(COFFEE_ELF_LOADER_PATCH
    "${CMAKE_CURRENT_LIST_DIR}/elf-loader-1.3.5-dynsym-cache-offset.patch")
if(NOT EXISTS "${COFFEE_ELF_LOADER_SOURCE}" OR
   NOT EXISTS "${COFFEE_ELF_LOADER_PATCH}")
    message(FATAL_ERROR "Pinned elf_loader dynsym patch inputs are missing")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${COFFEE_ELF_LOADER_PATCH}" "${COFFEE_ELF_LOADER_SOURCE}")
set(COFFEE_ELF_LOADER_PATCH_DIR
    "${CMAKE_BINARY_DIR}/coffee_elf_loader_patch")
set(COFFEE_ELF_LOADER_PATCH_SOURCE
    "${COFFEE_ELF_LOADER_PATCH_DIR}/src/esp_elf.c")
file(MAKE_DIRECTORY "${COFFEE_ELF_LOADER_PATCH_DIR}/src")
configure_file("${COFFEE_ELF_LOADER_SOURCE}"
    "${COFFEE_ELF_LOADER_PATCH_SOURCE}" COPYONLY)
file(READ "${COFFEE_ELF_LOADER_PATCH_SOURCE}"
    COFFEE_ELF_LOADER_PATCH_SOURCE_TEXT)
string(FIND "${COFFEE_ELF_LOADER_PATCH_SOURCE_TEXT}"
    "elf_remap_text(elf, symbol_addr)" COFFEE_ELF_LOADER_PATCHED)
if(COFFEE_ELF_LOADER_PATCHED EQUAL -1)
    find_program(COFFEE_GIT_EXECUTABLE git)
    if(NOT COFFEE_GIT_EXECUTABLE)
        message(FATAL_ERROR "git is required to patch pinned elf_loader 1.3.5")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
            "${COFFEE_GIT_EXECUTABLE}" -C
            "${COFFEE_ELF_LOADER_PATCH_DIR}" apply --check
            "${COFFEE_ELF_LOADER_PATCH}"
        RESULT_VARIABLE COFFEE_ELF_LOADER_PATCH_CHECK
        ERROR_VARIABLE COFFEE_ELF_LOADER_PATCH_ERROR)
    if(NOT COFFEE_ELF_LOADER_PATCH_CHECK EQUAL 0)
        message(FATAL_ERROR
            "Pinned elf_loader 1.3.5 source mismatch: ${COFFEE_ELF_LOADER_PATCH_ERROR}")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}"
            "${COFFEE_GIT_EXECUTABLE}" -C
            "${COFFEE_ELF_LOADER_PATCH_DIR}" apply
            "${COFFEE_ELF_LOADER_PATCH}"
        RESULT_VARIABLE COFFEE_ELF_LOADER_PATCH_RESULT
        ERROR_VARIABLE COFFEE_ELF_LOADER_PATCH_ERROR)
    if(NOT COFFEE_ELF_LOADER_PATCH_RESULT EQUAL 0)
        message(FATAL_ERROR
            "Could not patch pinned elf_loader 1.3.5: ${COFFEE_ELF_LOADER_PATCH_ERROR}")
    endif()
    message(STATUS "Applied the PSRAM dynsym address fix to elf_loader 1.3.5")
endif()
file(READ "${COFFEE_ELF_LOADER_PATCH_SOURCE}"
    COFFEE_ELF_LOADER_PATCH_SOURCE_TEXT)
string(FIND "${COFFEE_ELF_LOADER_PATCH_SOURCE_TEXT}"
    "elf_remap_text(elf, symbol_addr)" COFFEE_ELF_LOADER_PATCHED)
if(COFFEE_ELF_LOADER_PATCHED EQUAL -1)
    message(FATAL_ERROR "The build-local elf_loader source is not patched")
endif()

# The component target already exists at this point. Replace only its original
# esp_elf.c source path; all other pinned loader sources and target settings
# remain intact.
get_target_property(COFFEE_ELF_LOADER_TARGET_SOURCES
    ${COFFEE_ELF_LOADER_COMPONENT_LIB} SOURCES)
if(NOT COFFEE_ELF_LOADER_TARGET_SOURCES)
    message(FATAL_ERROR "Pinned elf_loader target has no source list")
endif()
set(COFFEE_ELF_LOADER_PATCHED_TARGET_SOURCES)
set(COFFEE_ELF_LOADER_SOURCE_REPLACED FALSE)
foreach(COFFEE_ELF_LOADER_TARGET_SOURCE IN LISTS
        COFFEE_ELF_LOADER_TARGET_SOURCES)
    get_filename_component(COFFEE_ELF_LOADER_TARGET_SOURCE_ABSOLUTE
        "${COFFEE_ELF_LOADER_TARGET_SOURCE}" ABSOLUTE
        BASE_DIR "${COFFEE_ELF_LOADER_COMPONENT_DIR}")
    if(COFFEE_ELF_LOADER_TARGET_SOURCE_ABSOLUTE STREQUAL
       COFFEE_ELF_LOADER_SOURCE)
        list(APPEND COFFEE_ELF_LOADER_PATCHED_TARGET_SOURCES
            "${COFFEE_ELF_LOADER_PATCH_SOURCE}")
        set(COFFEE_ELF_LOADER_SOURCE_REPLACED TRUE)
    else()
        list(APPEND COFFEE_ELF_LOADER_PATCHED_TARGET_SOURCES
            "${COFFEE_ELF_LOADER_TARGET_SOURCE}")
    endif()
endforeach()
if(NOT COFFEE_ELF_LOADER_SOURCE_REPLACED)
    message(FATAL_ERROR "Could not replace elf_loader's esp_elf.c source")
endif()
set_property(TARGET ${COFFEE_ELF_LOADER_COMPONENT_LIB} PROPERTY SOURCES
    "${COFFEE_ELF_LOADER_PATCHED_TARGET_SOURCES}")

target_include_directories(usermod_coffee_uart INTERFACE
    "${COFFEE_ELF_LOADER_COMPONENT_DIR}/include")
target_link_libraries(usermod_coffee_uart INTERFACE
    "$<LINK_ONLY:${COFFEE_ELF_LOADER_COMPONENT_LIB}>")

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
    -ffunction-sections
    -fdata-sections
    -mtext-section-literals
    -Os
)
