#!/bin/bash
# Build the application and check its stacks. Do not produce a deployable bundle.
set -euo pipefail
if [ "$#" != 2 ] || [ -e "$2" ]; then
    echo "Usage: $0 <completed-coffee-sdk> <new-experiment-directory>" >&2
    exit 2
fi
proj=$(cd "$(dirname "$0")/.." && pwd)
sdk=$(cd "$1" && pwd)
ui="$sdk/uiflow"
board="$ui/m5stack"
files="$proj/firmware/upstream"
python=$(command -v "${BUILD_PYTHON:-python3.12}")
export PATH="$sdk/bin:$PATH"
export IDF_PATH="$sdk/esp-idf" IDF_TOOLS_PATH="${COFFEE_IDF_TOOLS_PATH:-$sdk/idf-tools}"
export PYTHONDONTWRITEBYTECODE=1
source "$IDF_PATH/export.sh"
test "$(git -C "$IDF_PATH" rev-parse HEAD)" = 735507283d5b2f9fb363a1901172dbd9e847945d
test "$(git -C "$ui" rev-parse HEAD)" = 50e440780492aa847378c7d3477ab912f7063bac
test "$(git -C "$ui/micropython" rev-parse HEAD)" = 78ff170de9e32c79db6e64d3e33d2bd60002bdcd

# Use pristine upstream commits from the local cache. The existing release
# stager expects its output under uiflow/m5stack even for this standalone port.
mkdir -p "$2"
up=$(cd "$2" && pwd)
mp="$up/micropython"
port="$mp/ports/esp32"
mkdir "$mp"
git -C "$ui/micropython" archive HEAD | tar -xf - -C "$mp"
export GIT_CEILING_DIRECTORIES="$up"
native="$proj/firmware/native_transport"
module="$up/uiflow/m5stack/cmodules/coffee_uart"
libraries="$up/uiflow/m5stack/components/M5Unified"
mkdir -p "$module" "$libraries" "$port/components" "$port/boards/COFFEE_CORES3"
for name in berkeley-db-1.xx micropython-lib tinyusb; do
    revision=$(git -C "$ui/micropython" rev-parse "HEAD:lib/$name")
    git -C "$ui/micropython/lib/$name" archive "$revision" | tar -xf - -C "$mp/lib/$name"
done
for name in M5GFX M5Unified LGFX_Fonts; do
    mkdir -p "$libraries/$name"
    revision=$(git -C "$ui" rev-parse "HEAD:m5stack/components/M5Unified/$name")
    git -C "$board/components/M5Unified/$name" archive "$revision" | tar -xf - -C "$libraries/$name"
done
cp "$native/cores3_port_power_safety.hpp" "$libraries/M5Unified/src/utility/"
git -C "$libraries/M5Unified" apply "$native/m5unified-core-s3-porta-power.patch"
for name in M5GFX M5Unified; do ln -s "$libraries/$name" "$port/components/$name"; done
for name in espressif__mdns espressif__tinyusb; do
    ln -s "$board/managed_components/$name" "$port/components/$name"
done
ln -s "$sdk/dependencies" "$up/dependencies"
cp "$native"/*.[ch] "$native"/*.cpp "$native"/*.hpp "$native"/micropython.cmake "$module/"
cp "$proj/firmware/partitions_coffee_ota.csv" "$port/"
cp "$files"/{mpconfigboard.cmake,mpconfigboard.h,sdkconfig.board,_boot.py,manifest.py} "$port/boards/COFFEE_CORES3/"
for patch in "$native"/micropython-{thread-lock-fastpath,compile-stack-guard,startup-diagnostics}.patch "$files/main.patch"; do
    git -C "$mp" apply --unidiff-zero "$patch"
done
git -C "$mp" apply -p2 --directory=ports/esp32 --unidiff-zero \
    "$native/uiflow-runtime-stats-u64.patch"
# Only apply the UART ownership changes. Upstream lacks UIFlow's mode argument.
sed -e 's/ARG_flow, ARG_mode/ARG_flow/' "$native/uiflow-machine-uart.patch" |
    git -C "$mp" apply -p2 --include=ports/esp32/machine_uart.c -
grep -q 'coffee_machine_boot();' "$port/main.c"
grep -q 'coffee_uart_native_soft_reset_cleanup();' "$port/machine_uart.c"

"$python" "$proj/tools/build_release_bundle.py" stage --project "$proj" --workspace "$up"
make -C "$mp/mpy-cross" -j4
export IDF_COMPONENT_MANAGER=0
idf.py -C "$port" -B "$up/build" \
    -DMICROPY_BOARD=COFFEE_CORES3 \
    -DMICROPY_FROZEN_MANIFEST="$port/boards/COFFEE_CORES3/manifest.py" \
    -DUSER_C_MODULES="$module/micropython.cmake" build
cmp "$up/build/partition_table/partition-table.bin" \
    "$board/${COFFEE_BUILD_NAME:-build-coffee-atomic}/partition_table/partition-table.bin"
"$python" "$proj/tools/check_firmware_stacks.py" "$up/build/micropython.elf" \
    --toolchain-dir "$(dirname "$(command -v xtensa-esp32s3-elf-objcopy)")" \
    --output-dir "$up/stack-checks"
wc -c "$up/build/micropython.bin"
