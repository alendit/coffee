#!/bin/bash
# Run the host suites with the dependencies from a completed firmware build.
set -euo pipefail
if [ "$#" -ne 1 ]; then
    echo "Usage: $0 /path/to/firmware-build-workspace" >&2
    exit 2
fi
workspace=$(cd "$1" && pwd)
project=$(cd "$(dirname "$0")/.." && pwd)
cd "$project"

common_git_dir=$(git rev-parse --path-format=absolute --git-common-dir)
test_python=${COFFEE_TEST_PYTHON:-"${common_git_dir%/*}/.venv/bin/python"}
if ! "$test_python" -c 'from mcp import ClientSession, StdioServerParameters' >/dev/null 2>&1; then
    echo "Install tools/requirements.txt in the project .venv or set COFFEE_TEST_PYTHON." >&2
    exit 2
fi

export IDF_TOOLS_PATH=${COFFEE_IDF_TOOLS_PATH:-"$workspace/idf-tools"}
# ESP-IDF exports the toolchain version selected by its pinned checkout.
source "$workspace/esp-idf/export.sh"
export PYTHONPATH="$project" PYTHONDONTWRITEBYTECODE=1
export COFFEE_BUILD_WORKSPACE="$workspace" COFFEE_IDF_SOURCE="$workspace/esp-idf"
export COFFEE_SDMMC_IDF_SOURCE="$COFFEE_IDF_SOURCE" COFFEE_PANIC_IDF_SOURCE="$COFFEE_IDF_SOURCE"
export COFFEE_DIAG_IDF_PATH="$COFFEE_IDF_SOURCE"
export COFFEE_UIFLOW_SOURCE="$workspace/uiflow" COFFEE_DIAG_UIFLOW_PATH="$workspace/uiflow"
export COFFEE_DIAG_CAMERA_PATH="$workspace/uiflow/m5stack/components/esp32-camera"
export COFFEE_DIAG_BUILD_PATH="$workspace/uiflow/m5stack/${COFFEE_BUILD_NAME:-build-coffee-atomic}"
export COFFEE_MICROPYTHON_DIR="$workspace/uiflow/micropython" MICROPYTHON_SOURCE="$workspace/uiflow/micropython"

status=0
run() {
    echo "Running $*"
    "$@" || status=1
}
run "$test_python" - <<'PY'
import sys
import unittest

suite = unittest.defaultTestLoader.discover("tools", pattern="test_*.py")
result = unittest.TextTestRunner(verbosity=2).run(suite)
if result.skipped:
    print("The full host suite requires every test to run.", file=sys.stderr)
sys.exit(not result.wasSuccessful() or bool(result.skipped))
PY
for suite in analysis_worker browser_workspace browser_app; do
    run node "tools/test_$suite.js"
done
for check in bookoo_scale bookoo_scale_timer display_geometry pressure_sensor; do
    run "$test_python" "tools/test_$check.py"
done
run "$test_python" tools/test_esp32s3_uart_clock.py --idf-root "$COFFEE_IDF_SOURCE"
run "$test_python" -m tools.browser_source --check-source-refs
exit "$status"
