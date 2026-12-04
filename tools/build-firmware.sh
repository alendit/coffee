#!/bin/bash
# Build only. Commits/tags the version before compiling; never opens USB or flashes.
export PYTHONDONTWRITEBYTECODE=1
set -euo pipefail
reuse=0
if [ "${1:-}" = --reuse ]; then reuse=1; shift; fi
if [ "$#" -ne 1 ] || { [ "$reuse" = 0 ] && [ -e "$1" ]; }; then
    echo "Usage: $0 [--reuse] /absolute/path/to/build-workspace" >&2
    exit 2
fi
case "$1" in /*) ;; *) echo "Workspace must be an absolute path" >&2; exit 2;; esac
coffee_ble_diag_flag=${COFFEE_BLE_ATT_RX_DIAG:-0}
case "$coffee_ble_diag_flag" in
    0) coffee_ble_diag_cmake=OFF ;;
    1) coffee_ble_diag_cmake=ON ;;
    *) echo "COFFEE_BLE_ATT_RX_DIAG must be 0 or 1" >&2; exit 2 ;;
esac
project=$(cd "$(dirname "$0")/.." && pwd)
workspace=$1
release_output=${COFFEE_BUILD_OUTPUT:-"$workspace/artifact"}
browser_tools="$project/tools/browser-minifier"
if ! npm ls --prefix "$browser_tools" --depth=0 --include=dev --offline >/dev/null 2>&1; then
    echo "Install the locked browser tools with npm ci --prefix $browser_tools" >&2
    exit 2
fi
python_command=${BUILD_PYTHON:-python3.12}
build_name=${COFFEE_BUILD_NAME:-build-coffee-atomic}
case "$build_name" in ""|*/*) echo "Build name must be a single directory name" >&2; exit 2;; esac
python_executable=$(command -v "$python_command")
PYTHONPATH="$project" "$python_executable" -c \
    'import sys; from tools.firmware_version import require_committed_sources; require_committed_sources(sys.argv[1])' "$project"
# Check staged include closure, settings admission and SQLite history queries
# before spending a build stamp or invoking the target toolchain.
(cd "$project" && "$python_executable" -m unittest \
    tools.test_brew_native.NativeBrewTests.test_plugin_staging_keeps_project_sources_out_of_repo \
    tools.test_pump_strength.PumpStrengthTests.test_flow_settings_admission_is_available_to_c_binding \
    tools.test_shot_store.ShotStoreTests.test_real_sqlite_store_vfs_and_recovery)
mkdir -p "$workspace/bin"
ln -sf "$python_executable" "$workspace/bin/python3"
ln -sf "$python_executable" "$workspace/bin/python"
export PATH="$workspace/bin:$PATH"
idf_tools_path=${COFFEE_IDF_TOOLS_PATH:-"$workspace/idf-tools"}
export IDF_TOOLS_PATH="$idf_tools_path"
export IDF_PATH="$workspace/esp-idf"

if [ "$reuse" = 1 ]; then
    test "$(git -C "$workspace/uiflow" rev-parse HEAD)" = 50e440780492aa847378c7d3477ab912f7063bac
    test "$(git -C "$IDF_PATH" rev-parse HEAD)" = 735507283d5b2f9fb363a1901172dbd9e847945d
    git -C "$IDF_PATH" apply --reverse --check "$project/firmware/native_transport/coffee-panic-callers.patch"
    git -C "$workspace/uiflow" apply --reverse --unidiff-zero --check "$project/firmware/native_transport/uiflow-ota-main.patch"
    git -C "$workspace/uiflow" apply --reverse --check "$project/firmware/native_transport/uiflow-config-filesystem.patch"
    source "$IDF_PATH/export.sh"
    export ADF_PATH="$workspace/uiflow/esp-adf"
    cd "$workspace/uiflow/m5stack"
else
git clone --depth 1 --branch v5.5.4 --recursive --shallow-submodules \
    https://github.com/espressif/esp-idf.git "$IDF_PATH"
test "$(git -C "$IDF_PATH" rev-parse HEAD)" = 735507283d5b2f9fb363a1901172dbd9e847945d
"$IDF_PATH/install.sh" esp32s3
source "$IDF_PATH/export.sh"
python -m pip install future==1.0.0

git clone --depth 1 --branch 2.5.3 https://github.com/m5stack/uiflow-micropython.git "$workspace/uiflow"
test "$(git -C "$workspace/uiflow" rev-parse HEAD)" = 50e440780492aa847378c7d3477ab912f7063bac
cd "$workspace/uiflow"
git submodule update --init --depth 1 \
    tools/littlefs/mbed-littlefs m5stack/components/esp32-camera \
    m5stack/components/esp_dl m5stack/components/esp-code-scanner \
    m5stack/components/esp_zigbee_host m5stack/components/M5Unified/M5GFX \
    m5stack/components/M5Unified/LGFX_Fonts m5stack/components/M5Unified/M5Unified \
    m5stack/cmodules/lv_binding_micropython micropython esp-adf
git -C m5stack/cmodules/lv_binding_micropython submodule update --init --recursive --depth 1
git -C esp-adf submodule update --init --depth 1 components/esp-adf-libs components/esp-sr
git -C micropython submodule update --init --depth 1 lib/berkeley-db-1.xx lib/tinyusb lib/micropython-lib
git -C micropython fetch --depth 1 origin tag v1.27.0
test "$(git -C micropython rev-parse HEAD)" = 78ff170de9e32c79db6e64d3e33d2bd60002bdcd
export ADF_PATH="$workspace/uiflow/esp-adf"
test "$(git rev-parse HEAD:m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake)" = \
    8645daedb0848899fb76ee4d724d52ef04e2d4d4
git apply --unidiff-zero --check "$project/firmware/no-cloud-connector.patch"
git apply --unidiff-zero "$project/firmware/no-cloud-connector.patch"
if ! grep -q '^set(WEB_REPL_ENABLE 0)$' \
    "$workspace/uiflow/m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake" || \
    ! grep -q '^set(MICROPY_PY_LVGL 0)$' \
    "$workspace/uiflow/m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake"; then
    echo "Credential-free bootstrap must disable WebREPL and legacy LVGL" >&2
    exit 2
fi
cd m5stack

# Apply exactly the patch series selected by the pinned release's Makefile.
# git apply avoids requiring a separate quilt installation on the host.
apply_series() {
    local package=$1 variable=$2 patch_name series
    case "$variable" in
        LV_BINDING_PATCH_SERIES)
            series=$(gmake -s BOARD=M5STACK_CoreS3 --eval='print-series:;@echo $(LV_BINDING_PATCH_SERIES)' print-series)
            ;;
        MICROPYTHON_PATCH_SERIES)
            series=$(gmake -s BOARD=M5STACK_CoreS3 --eval='print-series:;@echo $(MICROPYTHON_PATCH_SERIES)' print-series)
            ;;
        IDF_PATH_PATCH_SERIES)
            series=$(gmake -s BOARD=M5STACK_CoreS3 --eval='print-series:;@echo $(IDF_PATH_PATCH_SERIES)' print-series)
            ;;
        ADF_PATCH_SERIES)
            series=$(gmake -s BOARD=M5STACK_CoreS3 --eval='print-series:;@echo $(ADF_PATCH_SERIES)' print-series)
            ;;
        M5GFX_PATCH_SERIES)
            series=$(gmake -s BOARD=M5STACK_CoreS3 --eval='print-series:;@echo $(M5GFX_PATCH_SERIES)' print-series)
            ;;
        ESP32_CAMERA_PATCH_SERIES)
            series=$(gmake -s BOARD=M5STACK_CoreS3 --eval='print-series:;@echo $(ESP32_CAMERA_PATCH_SERIES)' print-series)
            ;;
        *)
            echo "Unknown UIFlow patch series: $variable" >&2
            exit 2
            ;;
    esac
    for patch_name in $series; do
        git -C "$package" apply --check "$PWD/patches/$patch_name"
        git -C "$package" apply --whitespace=nowarn "$PWD/patches/$patch_name"
    done
}
apply_series "$PWD/cmodules/lv_binding_micropython" LV_BINDING_PATCH_SERIES
apply_series "$PWD/../micropython" MICROPYTHON_PATCH_SERIES
if ! grep -q 'MP_DEFINE_CONST_FUN_OBJ_1(esp_nic_set_default_obj' \
    "$workspace/uiflow/micropython/ports/esp32/network_common.c" || \
    ! grep -q 'MP_DECLARE_CONST_FUN_OBJ_1(esp_nic_set_default_obj)' \
    "$workspace/uiflow/micropython/ports/esp32/modnetwork.h"; then
    echo "UIFlow MicroPython patch 0023 did not provide set-default netif" >&2
    exit 2
fi
if ! grep -q 'ble_hs_state_ctx->max_services = 0' \
    "$workspace/uiflow/micropython/extmod/nimble/modbluetooth_nimble.c"; then
    echo "UIFlow MicroPython patch 0030 did not repair NimBLE dynamic GATT reset" >&2
    exit 2
fi
apply_series "$IDF_PATH" IDF_PATH_PATCH_SERIES
sdmmc_single_crc_retry_patch="$project/firmware/native_transport/coffee-sdmmc-single-sector-crc-retry.patch"
git -C "$IDF_PATH" apply --unidiff-zero --check "$sdmmc_single_crc_retry_patch"
git -C "$IDF_PATH" apply --unidiff-zero "$sdmmc_single_crc_retry_patch"
if ! grep -q 'coffee_single_crc_retries' \
    "$IDF_PATH/components/sdmmc/sdmmc_cmd.c"; then
    echo "single-sector SD SPI CRC retry patch was not installed" >&2
    exit 2
fi
uart_clock_patch="$project/firmware/native_transport/esp32s3-uart2-clock-state.patch"
git -C "$IDF_PATH" apply --check "$uart_clock_patch"
git -C "$IDF_PATH" apply "$uart_clock_patch"
# IDF 5.5.4 publishes this ESP32-S3 timing-tuning include directory even
# though its pinned source contains no headers there.
mspi_tuning_include_dir="$IDF_PATH/components/esp_hw_support/mspi_timing_tuning/port/esp32s3/include"
mkdir -p "$mspi_tuning_include_dir"
test -d "$mspi_tuning_include_dir"
spi_dma_cleanup_patch="$project/firmware/native_transport/spi-dma-setup-cleanup.patch"
git -C "$IDF_PATH" apply --unidiff-zero --check "$spi_dma_cleanup_patch"
git -C "$IDF_PATH" apply --unidiff-zero "$spi_dma_cleanup_patch"
if ! grep -q 'cleanup_priv_desc_setup(trans_desc, send_ptr, rcv_ptr)' \
    "$IDF_PATH/components/esp_driver_spi/src/gpspi/spi_master.c"; then
    echo "SPI DMA setup-failure cleanup patch was not installed" >&2
    exit 2
fi
coffee_panic_rtc_patch="$project/firmware/native_transport/coffee-panic-rtc.patch"
git -C "$IDF_PATH" apply --unidiff-zero --check "$coffee_panic_rtc_patch"
git -C "$IDF_PATH" apply --unidiff-zero "$coffee_panic_rtc_patch"
if ! grep -q 'coffee_panic_record_capture' \
    "$IDF_PATH/components/esp_system/panic.c" || \
    ! grep -q '.coffee_panic_rtc 0x50001C00 (NOLOAD)' \
    "$IDF_PATH/components/esp_system/ld/esp32s3/sections.ld.in" || \
    ! grep -q 'coffee panic RTC region must be exactly 1 KiB' \
    "$IDF_PATH/components/esp_system/ld/esp32s3/sections.ld.in"; then
    echo "fixed RTC panic record hook or linker reservation is missing" >&2
    exit 2
fi
panic_register_patch="$project/firmware/native_transport/coffee-panic-register-extension.patch"
git -C "$IDF_PATH" apply --unidiff-zero --check "$panic_register_patch"
git -C "$IDF_PATH" apply --unidiff-zero "$panic_register_patch"
panic_abort_context_patch="$project/firmware/native_transport/coffee-panic-abort-context.patch"
git -C "$IDF_PATH" apply --unidiff-zero --check "$panic_abort_context_patch"
git -C "$IDF_PATH" apply --unidiff-zero "$panic_abort_context_patch"
panic_callers_patch="$project/firmware/native_transport/coffee-panic-callers.patch"
git -C "$IDF_PATH" apply --check "$panic_callers_patch"
git -C "$IDF_PATH" apply "$panic_callers_patch"
if ! grep -q 'coffee_panic_record_abort_context' \
    "$IDF_PATH/components/newlib/src/abort.c" || \
    ! grep -q 'coffee_panic_record_abort_context' \
    "$IDF_PATH/components/esp_system/port/esp_system_chip.c"; then
    echo "libc/system abort retained-context hooks were not installed" >&2
    exit 2
fi
freertos_profile_patch="$project/firmware/native_transport/freertos-cpu-profile.patch"
git -C "$IDF_PATH" apply --unidiff-zero --check "$freertos_profile_patch"
git -C "$IDF_PATH" apply --unidiff-zero "$freertos_profile_patch"
queue_copy_diagnostic_patch="$project/firmware/native_transport/coffee-queue-copy-diagnostic.patch"
git -C "$IDF_PATH" apply --unidiff-zero --check "$queue_copy_diagnostic_patch"
git -C "$IDF_PATH" apply --unidiff-zero "$queue_copy_diagnostic_patch"
if ! grep -q 'coffee_panic_record_capture_with_registers' \
    "$IDF_PATH/components/esp_system/panic.c" || \
    ! grep -q 'coffee_panic_record_queue_copy_fault' \
    "$IDF_PATH/components/freertos/FreeRTOS-Kernel/queue.c"; then
    echo "queue-copy panic diagnostics were not installed" >&2
    exit 2
fi
# UIFlow's selected ESP-IDF patch deletes the v5.5 FATFS component. Restore
# that exact pinned file, then namespace its FatFS symbols: this firmware also
# links MicroPython's own oofatfs implementation in libmain.a.
git -C "$IDF_PATH" checkout -- components/fatfs/CMakeLists.txt
git -C "$IDF_PATH" apply \
    "$project/firmware/native_transport/idf-fatfs-symbol-namespace.patch"
# Make IDF FATFS headers and library available to the CoreS3 firmware target.
git -C "$workspace/uiflow" apply \
    "$project/firmware/native_transport/uiflow-native-fatfs.patch"
perl -pi -e 's/^set\(MICROPY_PY_LVGL 1\)$/set(MICROPY_PY_LVGL 0)/' \
    "$workspace/uiflow/m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake"
if ! grep -q '^set(MICROPY_PY_LVGL 0)$' \
    "$workspace/uiflow/m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake"; then
    echo "Could not disable the MicroPython LVGL path for native display ownership" >&2
    exit 2
fi
# The release's other M5Unified patches target C6/Nesso/Tab5/CoreMatrix/ToughC5.
# Some no longer apply to its pinned M5Unified tree; use the CoreS3 patches only.
git -C components/M5Unified/M5Unified apply --check "$PWD/patches/2006-Support-LTR553.patch"
git -C components/M5Unified/M5Unified apply --whitespace=nowarn "$PWD/patches/2006-Support-LTR553.patch"
patch --batch --forward --dry-run -d components/M5Unified/M5Unified -p1 < patches/2019-fix-touch-sensor.patch
patch --batch --forward -d components/M5Unified/M5Unified -p1 < patches/2019-fix-touch-sensor.patch
m5unified_root=components/M5Unified/M5Unified
cp "$project/firmware/native_transport/cores3_port_power_safety.hpp" \
    "$m5unified_root/src/utility/cores3_port_power_safety.hpp"
cores3_power_patch="$project/firmware/native_transport/m5unified-core-s3-porta-power.patch"
git -C "$m5unified_root" apply --check "$cores3_power_patch"
git -C "$m5unified_root" apply "$cores3_power_patch"
apply_series "$PWD/../esp-adf" ADF_PATCH_SERIES
apply_series "$PWD/components/M5Unified/M5GFX" M5GFX_PATCH_SERIES
apply_series "$PWD/components/esp32-camera" ESP32_CAMERA_PATCH_SERIES
camera_jpeg_scratch_patch="$project/firmware/native_transport/esp32-camera-jpeg-scratch-psram.patch"
camera_source="$workspace/uiflow/m5stack/components/esp32-camera"
git -C "$camera_source" apply --unidiff-zero --check "$camera_jpeg_scratch_patch"
git -C "$camera_source" apply --unidiff-zero "$camera_jpeg_scratch_patch"
camera_jpge_source="$camera_source/conversions/jpge.cpp"
camera_bmp_source="$camera_source/conversions/to_bmp.c"
if ! grep -Fq 'if (ensure_jpeg_scratch() == NULL) return false;' \
    "$camera_jpge_source" || \
    ! grep -Fq 'MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT' "$camera_jpge_source" || \
    ! grep -Fq 'if (working_buffer == NULL)' "$camera_bmp_source" || \
    [[ "$(grep -Fc 'ensure_jpeg_work_buffer()' "$camera_bmp_source")" -ne 3 ]]; then
    echo "JPEG scratch must use PSRAM and propagate allocation failure" >&2
    exit 2
fi

uiflow_task_info_path="$workspace/uiflow/m5stack/modesp32.c"
test "$(git -C "$workspace/uiflow" hash-object "$uiflow_task_info_path")" = \
    4dc6a2c1a0a8a5dd7cc257bd60c747b81b1ec6bb
uiflow_task_info_patch="$project/firmware/native_transport/uiflow-runtime-stats-u64.patch"
git -C "$workspace/uiflow" apply --unidiff-zero --check "$uiflow_task_info_patch"
git -C "$workspace/uiflow" apply --unidiff-zero "$uiflow_task_info_patch"
if ! grep -Fq 'configRUN_TIME_COUNTER_TYPE total_time;' "$uiflow_task_info_path" || \
    ! grep -Fq 'mp_obj_new_int_from_ull((unsigned long long)task_array[i].ulRunTimeCounter)' \
        "$uiflow_task_info_path" || \
    ! grep -Fq 'mp_obj_new_int_from_ull((unsigned long long)total_time)' \
        "$uiflow_task_info_path"; then
    echo "M5Stack task-info binding must preserve 64-bit runtime counters" >&2
    exit 2
fi

machine_uart_path="$workspace/uiflow/micropython/ports/esp32/machine_uart.c"
coffee_modules_path="$workspace/uiflow/m5stack/cmodules/cmodules.cmake"
test "$(git -C "$workspace/uiflow" hash-object "$machine_uart_path")" = \
    5d729e877093220a988896f623d80879bd6ebcf0
test "$(git -C "$workspace/uiflow" hash-object "$coffee_modules_path")" = \
    6df13296ee38de5ffe299c681d02d971001068c4
git -C "$workspace/uiflow" apply --unidiff-zero --check \
    "$project/firmware/native_transport/uiflow-machine-uart.patch"
git -C "$workspace/uiflow" apply --unidiff-zero \
    "$project/firmware/native_transport/uiflow-machine-uart.patch"
if ! grep -q 'coffee_machine_uart_reserve_native' "$machine_uart_path" || \
    ! grep -q 'coffee_uart_native_soft_reset_cleanup();' "$machine_uart_path" || \
    ! grep -q 'include(.*coffee_uart/micropython.cmake)' "$coffee_modules_path"; then
    echo "native UART ownership patch was not installed" >&2
    exit 2
fi
for patch_path in \
    "$project/firmware/native_transport/uiflow-config-filesystem.patch" \
    "$project/firmware/native_transport/sdkconfig-coffee-ota.patch" \
    "$project/firmware/native_transport/uiflow-ota-main.patch"; do
    if [[ "$patch_path" == */uiflow-ota-main.patch ]]; then
        test "$(git -C "$workspace/uiflow" hash-object \
            "$workspace/uiflow/m5stack/main.c")" = \
            "$(git -C "$workspace/uiflow" rev-parse HEAD:m5stack/main.c)"
        test "$(git -C "$workspace/uiflow" hash-object \
            "$workspace/uiflow/m5stack/modules/_boot.py")" = \
            "$(git -C "$workspace/uiflow" rev-parse HEAD:m5stack/modules/_boot.py)"
        git -C "$workspace/uiflow" apply --unidiff-zero --check "$patch_path"
        git -C "$workspace/uiflow" apply --unidiff-zero "$patch_path"
        if ! grep -q 'coffee_ota_watchdog_start();' \
            "$workspace/uiflow/m5stack/main.c" || \
            ! grep -q 'coffee_usb_ota_poc_test_hold_if_requested();' \
            "$workspace/uiflow/m5stack/main.c" || \
            ! grep -q 'pyexec_frozen_module("coffee_main.py", true)' \
            "$workspace/uiflow/m5stack/main.c" || \
            ! grep -q 'pyexec_frozen_module("coffee_boot.py", true)' \
            "$workspace/uiflow/m5stack/main.c" || \
            grep -q 'main_ota_temp.py' \
            "$workspace/uiflow/m5stack/modules/_boot.py"; then
            echo "pending-verify watchdog or frozen application entry is missing" >&2
            exit 2
        fi
    else
        git -C "$workspace/uiflow" apply --check "$patch_path"
        git -C "$workspace/uiflow" apply "$patch_path"
    fi
done
uiflow_brew_patch="$project/firmware/native_transport/uiflow-native-brew.patch"
git -C "$workspace/uiflow" apply --check "$uiflow_brew_patch"
git -C "$workspace/uiflow" apply "$uiflow_brew_patch"
uiflow_qr_psram_patch="$project/firmware/native_transport/uiflow-image-qr-psram.patch"
git -C "$workspace/uiflow" apply --unidiff-zero --check "$uiflow_qr_psram_patch"
git -C "$workspace/uiflow" apply --unidiff-zero "$uiflow_qr_psram_patch"
uiflow_qr_source="$workspace/uiflow/m5stack/cmodules/omv/modules/py_image.c"
if ! grep -Fq 'heap_caps_calloc(1, sizeof(*qr_scratch)' \
    "$uiflow_qr_source" || \
    ! grep -Fq 'MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT' \
        "$uiflow_qr_source" || \
    ! grep -Fq 'quirc_decode(&qr_scratch->code, &qr_scratch->data)' \
        "$uiflow_qr_source"; then
    echo "PSRAM-backed QR scratch patch was not installed" >&2
    exit 2
fi
uiflow_jpg_error_patch="$project/firmware/native_transport/uiflow-jpg-error-propagation.patch"
git -C "$workspace/uiflow" apply --unidiff-zero --check \
    "$uiflow_jpg_error_patch"
git -C "$workspace/uiflow" apply --unidiff-zero \
    "$uiflow_jpg_error_patch"
uiflow_jpg_source="$workspace/uiflow/m5stack/cmodules/omv/modules/py_jpg.c"
if ! grep -Fq 'if (!fmt2jpg(' "$uiflow_jpg_source" || \
    ! grep -Fq 'if (!jpg2rgb565(' "$uiflow_jpg_source"; then
    echo "JPEG scratch allocation failures are not propagated to Python" >&2
    exit 2
fi
micropython_elf_loader_patch="$project/firmware/native_transport/micropython-elf-loader.patch"
git -C "$workspace/uiflow/micropython" apply --check \
    "$micropython_elf_loader_patch"
git -C "$workspace/uiflow/micropython" apply \
    "$micropython_elf_loader_patch"
micropython_thread_lock_patch="$project/firmware/native_transport/micropython-thread-lock-fastpath.patch"
git -C "$workspace/uiflow/micropython" apply --check \
    "$micropython_thread_lock_patch"
git -C "$workspace/uiflow/micropython" apply \
    "$micropython_thread_lock_patch"
micropython_compile_stack_patch="$project/firmware/native_transport/micropython-compile-stack-guard.patch"
git -C "$workspace/uiflow/micropython" apply --unidiff-zero --check \
    "$micropython_compile_stack_patch"
git -C "$workspace/uiflow/micropython" apply --unidiff-zero \
    "$micropython_compile_stack_patch"
micropython_startup_diagnostics_patch="$project/firmware/native_transport/micropython-startup-diagnostics.patch"
git -C "$workspace/uiflow/micropython" apply --check \
    "$micropython_startup_diagnostics_patch"
git -C "$workspace/uiflow/micropython" apply \
    "$micropython_startup_diagnostics_patch"
micropython_compile_stack_guards=$(grep -F -c 'mp_cstack_check();' \
    "$workspace/uiflow/micropython/py/compile.c") || \
    micropython_compile_stack_guards=0
if [ "$micropython_compile_stack_guards" -lt 3 ]; then
    echo "MicroPython compiler stack guards were not installed" >&2
    exit 2
fi
if ! grep -Fq 'self->waiters += 1;' \
    "$workspace/uiflow/micropython/py/modthread.c" || \
    ! grep -Fq 'MP_THREAD_MUTEX_UNLOCK_NO_YIELD(mutex)' \
    "$workspace/uiflow/micropython/ports/esp32/mpthreadport.h" || \
    ! grep -Fq 'if (self->waiters == 0)' \
    "$workspace/uiflow/micropython/py/modthread.c"; then
    echo "waiter-aware MicroPython thread-lock patch was not installed" >&2
    exit 2
fi
if ! grep -q 'boards/sdkconfig.coffee_brew' \
    "$workspace/uiflow/m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake" || \
    ! grep -q 'boards/sdkconfig.coffee_ble' \
    "$workspace/uiflow/m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake" || \
    ! grep -Fq '#define MICROPY_PY_BLUETOOTH                (0)' \
    "$workspace/uiflow/m5stack/boards/M5STACK_CoreS3/mpconfigboard.h" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE=6144' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_ROLE_CENTRAL=y' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_ROLE_OBSERVER=y' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_GATT_CLIENT=y' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_GATT_SERVER=y' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq '# CONFIG_BT_NIMBLE_ROLE_BROADCASTER is not set' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -Fq 'CONFIG_BT_CTRL_BLE_MAX_ACT=2' \
    "$workspace/uiflow/m5stack/boards/sdkconfig.coffee_ble" || \
    ! grep -q 'coffee_ble.c' \
    "$project/firmware/native_transport/micropython.cmake" || \
    ! grep -q 'bookoo_scale_lifecycle.c' \
    "$project/firmware/native_transport/micropython.cmake" || \
    ! grep -q 'elf_loader' \
    "$workspace/uiflow/micropython/ports/esp32/esp32_common.cmake" || \
    ! grep -q 'espressif/elf_loader: "==1.3.5"' \
    "$workspace/uiflow/m5stack/main/idf_component.yml"; then
    echo "Pinned Coffee NimBLE GATT roles or native loader integration is incomplete" >&2
    exit 2
fi
cp "$project/firmware/partitions_coffee_ota.csv" \
   "$workspace/uiflow/m5stack/partitions_coffee_ota.csv"
mkdir -p cmodules/coffee_uart
# Keep native staging in step with the sources and local headers selected by
# micropython.cmake. The release payload is generated by stage below.
fi
# Apply on both fresh and reused workspaces; sensor initialization reads these
# const tables in normal task context, with no DMA or cache-off access.
camera_source="$workspace/uiflow/m5stack/components/esp32-camera"
camera_sensor_rodata_patch="$project/firmware/native_transport/esp32-camera-register-tables-flash.patch"
expected_camera_revision=$(git -C "$workspace/uiflow" \
    rev-parse HEAD:m5stack/components/esp32-camera)
test "$(git -C "$camera_source" rev-parse HEAD)" = "$expected_camera_revision"
if git -C "$camera_source" apply --check "$camera_sensor_rodata_patch" 2>/dev/null; then
    git -C "$camera_source" apply "$camera_sensor_rodata_patch"
elif ! git -C "$camera_source" apply --reverse --check \
        "$camera_sensor_rodata_patch"; then
    echo "Camera register table placement patch is incomplete or incompatible" >&2
    exit 2
fi
cp "$project"/firmware/native_transport/*.[ch] \
   "$project"/firmware/native_transport/*.cpp \
   "$project"/firmware/native_transport/*.hpp \
   "$project/firmware/native_transport/micropython.cmake" \
   "$project/firmware/native_transport/elf-loader-1.3.5-dynsym-cache-offset.patch" \
   "$project/firmware/native_transport/nimble-att-rx-diagnostic.patch" \
   "$project/firmware/native_transport/nimble-att-dispatch-diagnostic.patch" \
   "$project/firmware/native_transport/nimble-att-trace-diagnostic.patch" \
   cmodules/coffee_uart/

"$python_executable" "$project/tools/build_release_bundle.py" stage \
    --project "$project" --workspace "$workspace"
make BOARD=M5STACK_CoreS3 BUILD="$build_name" littlefs
make BOARD=M5STACK_CoreS3 BUILD=build mpy-cross
coffee_native_cmake_args=(
    "-DUSER_C_MODULES=$PWD/cmodules/cmodules.cmake"
    "-DMICROPY_FROZEN_MANIFEST=$project/firmware/native_transport/manifest.py"
    "-DCOFFEE_BLE_ATT_RX_DIAG=$coffee_ble_diag_cmake"
)
# Resolve managed IDF components before applying component-local size flags.
# The subsequent normal build reconfigures from these same inputs.
idf.py -C "$PWD" -B "$build_name" \
    -DMICROPY_BOARD=M5STACK_CoreS3 -DBUILD_WITH_LVGL= \
    "${coffee_native_cmake_args[@]}" -DBOARD_TYPE=cores3 reconfigure
peripheral_size_patch="$project/firmware/native_transport/peripheral-size-fit.patch"
uiflow_root="$workspace/uiflow"
if [ "$reuse" = 0 ]; then
patch --batch --forward --dry-run -d "$uiflow_root" -p1 < "$peripheral_size_patch"
patch --batch --forward -d "$uiflow_root" -p1 < "$peripheral_size_patch"
fi
for component_cmake in \
    m5stack/components/esp_dl/esp-dl/CMakeLists.txt \
    m5stack/components/esp32-camera/CMakeLists.txt \
    m5stack/managed_components/espressif__esp_jpeg/CMakeLists.txt \
    m5stack/components/esp_dl/models/human_face_detect/CMakeLists.txt \
    m5stack/components/esp_dl/models/pedestrian_detect/CMakeLists.txt \
    m5stack/components/esp_dl/models/human_face_recognition/CMakeLists.txt \
    m5stack/managed_components/espressif__quirc/CMakeLists.txt \
    esp-adf/components/audio_pipeline/CMakeLists.txt \
    m5stack/managed_components/espressif__esp_codec_dev/CMakeLists.txt \
    esp-adf/components/esp-adf-libs/CMakeLists.txt; do
    if ! grep -Fq 'target_compile_options(${COMPONENT_LIB} PRIVATE -Os)' \
        "$uiflow_root/$component_cmake"; then
        echo "Component-local size option was not applied: $component_cmake" >&2
        exit 2
    fi
done
make BOARD=M5STACK_CoreS3 BUILD="$build_name" \
    CMAKE_ARGS="${coffee_native_cmake_args[*]}" \
    pack_all
coffee_toolchain_dir=$(dirname "$(command -v xtensa-esp32s3-elf-objcopy)")
"$python_executable" "$project/tools/check_firmware_stacks.py" \
    "$PWD/$build_name/micropython.elf" \
    --toolchain-dir "$coffee_toolchain_dir" --output-dir "$workspace/stack-checks"
# CMake caches bind to an absolute source directory. Keep recovery caches per
# checkout so --reuse also works when another worktree uses this toolchain.
recovery_source_id=$("$python_executable" -c \
    'import hashlib, os, sys; print(hashlib.sha256(os.fsencode(sys.argv[1])).hexdigest()[:16])' \
    "$project/firmware/recovery")
recovery_build_dir="$workspace/build-coffee-recovery-$recovery_source_id"
recovery_sdkconfig="$workspace/recovery-sdkconfig"
idf.py -C "$project/firmware/recovery" -B "$recovery_build_dir" \
    -D "SDKCONFIG=$recovery_sdkconfig" build
"$python_executable" "$project/tools/build_release_bundle.py" finish \
    --project "$project" --workspace "$workspace" \
    --firmware "$PWD/$build_name/micropython.bin" \
    --recovery "$recovery_build_dir/coffee_recovery.bin" \
    --bootloader "$PWD/$build_name/bootloader/bootloader.bin" \
    --partition-table "$PWD/$build_name/partition_table/partition-table.bin" \
    --nvs "$PWD/$build_name/nvs.bin" \
    --user-fs "$PWD/$build_name/fs-user.bin" \
    --output "$release_output"
cp "$PWD/$build_name/micropython.elf" "$release_output/micropython.elf"
cp "$recovery_build_dir/coffee_recovery.elf" "$release_output/recovery.elf"
mkdir -p "$release_output/stack-checks"
cp "$workspace/stack-checks/"*.log "$workspace/stack-checks/result.json" \
    "$release_output/stack-checks/"
