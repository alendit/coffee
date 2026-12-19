#!/bin/bash
# Build only. Commits/tags the version before compiling; never opens USB or flashes.
export PYTHONDONTWRITEBYTECODE=1
set -euo pipefail
reuse=0
if [ "${1:-}" = --reuse ]; then reuse=1; shift; fi
if [ "$#" -ne 1 ] || { [ "$reuse" = 0 ] && [ -e "$1" ]; }; then
    echo "Usage: $0 [--reuse] /absolute/path/to/build-workspace
    --reuse keeps the SDK workspace. Every build commits and tags a new version." >&2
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
source_revision=$(git -C "$project" rev-parse HEAD)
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
    tools.test_brew_native.NativeBrewTests.test_linked_pid_with_serialized_settings \
    tools.test_pump_strength.PumpStrengthTests.test_flow_settings_admission_is_available_to_c_binding \
    tools.test_shot_store.ShotStoreTests.test_real_sqlite_store_vfs_and_recovery)
mkdir -p "$workspace/bin"
ln -sf "$python_executable" "$workspace/bin/python3"
ln -sf "$python_executable" "$workspace/bin/python"
export PATH="$workspace/bin:$PATH"
idf_tools_path=${COFFEE_IDF_TOOLS_PATH:-"$workspace/idf-tools"}
export IDF_TOOLS_PATH="$idf_tools_path"
export IDF_PATH="$workspace/esp-idf"

mp="$workspace/micropython"
port="$mp/ports/esp32"
board="$project/firmware/upstream"
native="$project/firmware/native_transport"
module="$workspace/coffee_uart"
build_dir="$workspace/$build_name"
m5="$port/components/m5unified"
gfx="$port/components/m5gfx"
pins="$project/firmware/runtime.json"

revision() {
    "$python_executable" -c 'import json,sys; print(json.load(open(sys.argv[1]))["build_revisions"][sys.argv[2]])' "$pins" "$1"
}

checkout_component() {
    local path=$1 name=$2
    git init -q "$path"
    git -C "$path" fetch --quiet --depth 1 "https://github.com/m5stack/$name.git" "$(revision "$name")"
    git -C "$path" checkout --quiet --detach FETCH_HEAD
}

if [ "$reuse" = 0 ]; then
    git clone --depth 1 --branch v5.5.5 --recursive --shallow-submodules --jobs 6 \
        https://github.com/espressif/esp-idf.git "$IDF_PATH"
    git clone --depth 1 --branch v1.27.0 https://github.com/micropython/micropython.git "$mp"
    git -C "$mp" submodule update --init --depth 1 lib/berkeley-db-1.xx lib/tinyusb lib/micropython-lib
    checkout_component "$m5" M5Unified
    checkout_component "$gfx" M5GFX
fi
for pair in "esp_idf:$IDF_PATH" "micropython:$mp" "M5Unified:$m5" "M5GFX:$gfx"; do
    if [ "$(git -C "${pair#*:}" rev-parse HEAD)" != "$(revision "${pair%%:*}")" ]; then
        echo "Unexpected ${pair%%:*} revision. Start with a new workspace." >&2
        exit 2
    fi
done

idf_patches=(
    coffee-sdmmc-single-sector-crc-retry
    spi-dma-setup-cleanup coffee-panic-rtc coffee-panic-register-extension
    coffee-panic-abort-context coffee-panic-callers freertos-cpu-profile
    coffee-queue-copy-diagnostic idf-fatfs-symbol-namespace
)
mp_patches=(
    micropython-thread-lock-fastpath micropython-compile-stack-guard
    micropython-startup-diagnostics micropython-machine-uart micropython-runtime-stats-u64
)
# A reused CMake cache also contains resolved board defaults. Rebuild from
# scratch when either the patch series or board configuration changes.
patch_files=("$board/main.patch" "$board/sdkconfig.board" "$board/mpconfigboard.cmake"
             "$native/m5unified-cores3.patch")
for name in "${idf_patches[@]}" "${mp_patches[@]}"; do patch_files+=("$native/$name.patch"); done
sdk_inputs=$(git hash-object "${patch_files[@]}")
if [ "$reuse" = 1 ]; then
    if [ ! -f "$workspace/sdk-inputs" ] || [ "$(<"$workspace/sdk-inputs")" != "$sdk_inputs" ]; then
        echo "SDK patches or defaults changed. Start with a new workspace." >&2
        exit 2
    fi
    git -C "$mp" apply --reverse --check --unidiff-zero "$board/main.patch"
    git -C "$IDF_PATH" apply --reverse --check "$native/coffee-panic-callers.patch"
    git -C "$m5" apply --unidiff-zero --reverse --check "$native/m5unified-cores3.patch"
else
    for name in "${idf_patches[@]}"; do git -C "$IDF_PATH" apply --unidiff-zero "$native/$name.patch"; done
    for name in "${mp_patches[@]}"; do git -C "$mp" apply --unidiff-zero "$native/$name.patch"; done
    git -C "$mp" apply --unidiff-zero "$board/main.patch"
    git -C "$m5" apply --unidiff-zero "$native/m5unified-cores3.patch"
    "$IDF_PATH/install.sh" esp32s3
    printf '%s\n' "$sdk_inputs" > "$workspace/sdk-inputs"
fi
# The pinned IDF exports this empty include directory even though Git omits it.
mkdir -p "$IDF_PATH/components/esp_hw_support/mspi_timing_tuning/port/esp32s3/include"
source "$IDF_PATH/export.sh"
cp "$native/cores3_port_power_safety.hpp" "$m5/src/utility/"
mkdir -p "$port/boards/COFFEE_CORES3" "$module"
cp "$board"/{mpconfigboard.cmake,mpconfigboard.h,sdkconfig.board,_boot.py,manifest.py} \
    "$port/boards/COFFEE_CORES3/"
cp "$project/firmware/partitions_coffee_ota.csv" "$port/"
cp "$native"/*.[ch] "$native"/*.cpp "$native"/*.hpp "$native"/*.cmake \
    "$native"/nimble-att-*-diagnostic.patch "$module/"

"$python_executable" "$project/tools/build_release_bundle.py" stage \
    --project "$project" --workspace "$workspace"
# Even with a cached SDK, reject a stale stamp or intervening source edit
# before the first firmware compilation.
PYTHONPATH="$project" "$python_executable" -c \
    'import sys; from tools.firmware_version import verify_fresh_build; verify_fresh_build(*sys.argv[1:])' \
    "$project" "$source_revision"
bash "$project/tools/build-rust.sh" "$workspace"
make -C "$mp/mpy-cross" -j4
idf.py -C "$port" -B "$build_dir" \
    -DMICROPY_BOARD=COFFEE_CORES3 \
    -DMICROPY_FROZEN_MANIFEST="$port/boards/COFFEE_CORES3/manifest.py" \
    -DUSER_C_MODULES="$module/micropython.cmake" \
    -DCOFFEE_BLE_ATT_RX_DIAG="$coffee_ble_diag_cmake" build
coffee_toolchain_dir=$(dirname "$(command -v xtensa-esp32s3-elf-objcopy)")
COFFEE_RUST_ARCHIVE="$module/libcoffee.a" \
"$python_executable" "$project/tools/check_firmware_stacks.py" \
    "$build_dir/micropython.elf" \
    --toolchain-dir "$coffee_toolchain_dir" --output-dir "$workspace/stack-checks"
# CMake caches bind to an absolute source directory. Keep recovery caches per
# checkout so --reuse also works when another worktree uses this toolchain.
recovery_source_id=$("$python_executable" -c \
    'import hashlib, os, sys; print(hashlib.sha256(os.fsencode(sys.argv[1])).hexdigest()[:16])' \
    "$project/firmware/recovery")
recovery_build_dir="$workspace/build-coffee-recovery-$recovery_source_id"
recovery_sdkconfig="$workspace/recovery-sdkconfig"
idf.py -C "$project/firmware/recovery" -B "$recovery_build_dir" \
    -D "COFFEE_RUST_ARCHIVE=$module/libcoffee.a" \
    -D "SDKCONFIG=$recovery_sdkconfig" build
COFFEE_RUST_ARCHIVE="$module/libcoffee.a" \
"$python_executable" "$project/tools/check_firmware_stacks.py" \
    "$recovery_build_dir/coffee_recovery.elf" --recovery \
    --toolchain-dir "$coffee_toolchain_dir" --output-dir "$workspace/stack-checks/recovery"
"$python_executable" "$project/tools/build_release_bundle.py" finish \
    --project "$project" --workspace "$workspace" \
    --firmware "$build_dir/micropython.bin" \
    --recovery "$recovery_build_dir/coffee_recovery.bin" \
    --bootloader "$build_dir/bootloader/bootloader.bin" \
    --partition-table "$build_dir/partition_table/partition-table.bin" \
    --output "$release_output"
cp "$build_dir/micropython.elf" "$release_output/micropython.elf"
cp "$recovery_build_dir/coffee_recovery.elf" "$release_output/recovery.elf"
mkdir -p "$release_output/stack-checks"
cp "$workspace/stack-checks/"*.log "$workspace/stack-checks/result.json" \
    "$release_output/stack-checks/"
mkdir -p "$release_output/stack-checks/recovery"
cp "$workspace/stack-checks/recovery/result.json" "$release_output/stack-checks/recovery/"
