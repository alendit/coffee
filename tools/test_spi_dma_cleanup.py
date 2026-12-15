"""Fault-inject the pinned SPI DMA setup cleanup through production C functions."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / "firmware" / "native_transport" / "spi-dma-setup-cleanup.patch"
DEFAULT_IDF = Path(
    "/private/tmp/coffee-display-lifecycle-dependencies-20261018/esp-idf")
PINNED_IDF_REVISION = json.loads(
    (ROOT / "firmware/runtime.json").read_text())["build_revisions"]["esp_idf"]
SPI_SOURCE = Path("components/esp_driver_spi/src/gpspi/spi_master.c")


_C_PREFIX = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SPI_MASTER_ISR_ATTR
#define SPI3_HOST 3
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NOT_SUPPORTED 0x103
#define ESP_FAIL 0x104
#define MALLOC_CAP_DMA 1U
#define MALLOC_CAP_SPIRAM 2U
#define MALLOC_CAP_INTERNAL 4U
#define SPI_TRANS_USE_RXDATA 1U
#define SPI_TRANS_USE_TXDATA 2U
#define SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL 4U
#define SPI_TRANS_DMA_USE_PSRAM 8U
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 1U
#define ESP_CACHE_MSYNC_FLAG_UNALIGNED 2U
#define ESP_CACHE_MSYNC_FLAG_DIR_M2C 4U
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define ESP_RETURN_ON_FALSE_ISR(cond, error, tag, fmt, ...) \
    do { (void)(tag); (void)(fmt); if (!(cond)) return (error); } while (0)
#define ESP_EARLY_LOGV(...) do { } while (0)
#define SPI_TAG "spi_test"

typedef int esp_err_t;
typedef struct {
    uint32_t dma_align_tx_ext;
    uint32_t dma_align_tx_int;
    uint32_t dma_align_rx_ext;
    uint32_t dma_align_rx_int;
} spi_dma_context_t;
typedef struct {
    bool dma_enabled;
    uint32_t cache_align_ext;
    uint32_t cache_align_int;
} spi_bus_attr_t;
typedef struct {
    int id;
    spi_dma_context_t *dma_ctx;
    spi_bus_attr_t *bus_attr;
} spi_host_t;
typedef struct {
    uint32_t length;
    uint32_t rxlength;
    uint32_t flags;
    const void *tx_buffer;
    void *rx_buffer;
    uint8_t tx_data[4];
    uint8_t rx_data[4];
} spi_transaction_t;
typedef struct {
    spi_transaction_t *trans;
    const uint32_t *buffer_to_send;
    uint32_t *buffer_to_rcv;
} spi_trans_priv_t;

_Alignas(32) static uint8_t g_dma_buffers[2][64];
_Alignas(32) static uint8_t g_tx_original[32];
_Alignas(32) static uint8_t g_rx_original[32];
static bool g_dma_originals_capable;
static int g_alloc_fail_at;
static int g_alloc_calls;
static int g_alloc_successes;
static int g_sync_fail_at;
static int g_sync_calls;
static int g_copy_calls;
static int g_null_copy_calls;
static int g_free_calls;
static int g_double_free_calls;
static int g_unexpected_free_calls;
static bool g_freed[2];
static spi_dma_context_t g_dma_context;
static spi_bus_attr_t g_bus_attr;
static spi_host_t g_host;
static spi_transaction_t g_transaction;

static bool is_dma_allocation(const void *pointer) {
    for (int index = 0; index < g_alloc_successes; ++index) {
        if (pointer == (const void *)g_dma_buffers[index]) return true;
    }
    return false;
}

static bool esp_ptr_external_ram(const void *pointer) {
    (void)pointer;
    return false;
}

static bool esp_ptr_dma_capable(const void *pointer) {
    return g_dma_originals_capable || is_dma_allocation(pointer);
}

static bool esp_ptr_dma_ext_capable(const void *pointer) {
    return g_dma_originals_capable || is_dma_allocation(pointer);
}

static void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps) {
    (void)alignment;
    (void)size;
    (void)caps;
    ++g_alloc_calls;
    if (g_alloc_calls == g_alloc_fail_at || g_alloc_successes >= 2) return NULL;
    return g_dma_buffers[g_alloc_successes++];
}

static int esp_cache_msync(void *pointer, size_t size, uint32_t flags) {
    (void)pointer;
    (void)size;
    (void)flags;
    ++g_sync_calls;
    return g_sync_calls == g_sync_fail_at ? ESP_FAIL : ESP_OK;
}

static void spy_free(void *pointer) {
    if (pointer == NULL) return;
    for (int index = 0; index < g_alloc_successes; ++index) {
        if (pointer == g_dma_buffers[index]) {
            if (g_freed[index]) {
                ++g_double_free_calls;
            } else {
                g_freed[index] = true;
                ++g_free_calls;
            }
            return;
        }
    }
    ++g_unexpected_free_calls;
}

static void *spy_memcpy(void *destination, const void *source, size_t count) {
    ++g_copy_calls;
    if (destination == NULL || source == NULL) {
        ++g_null_copy_calls;
        return destination;
    }
    uint8_t *out = destination;
    const uint8_t *in = source;
    for (size_t index = 0; index < count; ++index) out[index] = in[index];
    return destination;
}

#define free spy_free
#define memcpy spy_memcpy

static void reset_case(bool originals_dma_capable) {
    g_dma_originals_capable = originals_dma_capable;
    g_alloc_fail_at = 0;
    g_alloc_calls = 0;
    g_alloc_successes = 0;
    g_sync_fail_at = 0;
    g_sync_calls = 0;
    g_copy_calls = 0;
    g_null_copy_calls = 0;
    g_free_calls = 0;
    g_double_free_calls = 0;
    g_unexpected_free_calls = 0;
    for (int index = 0; index < 2; ++index) {
        g_freed[index] = false;
        for (int byte = 0; byte < 64; ++byte) g_dma_buffers[index][byte] = 0;
    }
    for (int byte = 0; byte < 32; ++byte) {
        g_tx_original[byte] = (uint8_t)(0x10 + byte);
        g_rx_original[byte] = 0x5a;
    }
    g_dma_context = (spi_dma_context_t){4, 4, 4, 4};
    g_bus_attr = (spi_bus_attr_t){true, 1, 1};
    g_host = (spi_host_t){2, &g_dma_context, &g_bus_attr};
    g_transaction = (spi_transaction_t){
        .length = 32, .rxlength = 32, .flags = 0,
        .tx_buffer = g_tx_original, .rx_buffer = g_rx_original,
    };
}

static bool rx_is_sentinel(void) {
    for (int index = 0; index < 32; ++index) {
        if (g_rx_original[index] != 0x5a) return false;
    }
    return true;
}

static bool no_ownership_errors(void) {
    return g_null_copy_calls == 0 && g_double_free_calls == 0 &&
           g_unexpected_free_calls == 0;
}
'''

_C_SUFFIX = r'''
int main(void) {
    spi_trans_priv_t priv = {};
    reset_case(false);
    g_alloc_fail_at = 1;
    priv.trans = &g_transaction;
    if (setup_priv_desc(&g_host, &priv) != ESP_ERR_NO_MEM ||
        g_alloc_calls != 1 || g_alloc_successes != 0 || g_free_calls != 0 ||
        g_copy_calls != 0 || !rx_is_sentinel() || !no_ownership_errors()) return 1;

    reset_case(false);
    g_alloc_fail_at = 2;
    priv = (spi_trans_priv_t){.trans = &g_transaction};
    if (setup_priv_desc(&g_host, &priv) != ESP_ERR_NO_MEM ||
        g_alloc_successes != 1 || g_free_calls != 1 || !g_freed[0] ||
        g_copy_calls != 1 || !rx_is_sentinel() || !no_ownership_errors()) return 2;

    reset_case(false);
    g_bus_attr.cache_align_int = 4;
    g_sync_fail_at = 1;
    priv = (spi_trans_priv_t){.trans = &g_transaction};
    if (setup_priv_desc(&g_host, &priv) != ESP_ERR_INVALID_ARG ||
        g_sync_calls != 1 || g_alloc_successes != 1 || g_free_calls != 1 ||
        !g_freed[0] || g_copy_calls != 1 || !rx_is_sentinel() ||
        !no_ownership_errors()) return 3;

    reset_case(false);
    g_bus_attr.cache_align_int = 4;
    g_sync_fail_at = 2;
    priv = (spi_trans_priv_t){.trans = &g_transaction};
    if (setup_priv_desc(&g_host, &priv) != ESP_ERR_INVALID_ARG ||
        g_sync_calls != 2 || g_alloc_successes != 2 || g_free_calls != 2 ||
        !g_freed[0] || !g_freed[1] || g_copy_calls != 1 ||
        !rx_is_sentinel() || !no_ownership_errors()) return 4;

    reset_case(false);
    priv = (spi_trans_priv_t){.trans = &g_transaction};
    if (setup_priv_desc(&g_host, &priv) != ESP_OK || g_alloc_successes != 2 ||
        g_free_calls != 0 || g_copy_calls != 1 || !no_ownership_errors()) return 5;
    for (int index = 0; index < 4; ++index) {
        g_dma_buffers[1][index] = (uint8_t)(0xa0 + index);
    }
    uninstall_priv_desc(&priv);
    if (g_free_calls != 2 || !g_freed[0] || !g_freed[1] ||
        g_copy_calls != 2 || !no_ownership_errors()) return 6;
    for (int index = 0; index < 4; ++index) {
        if (g_rx_original[index] != (uint8_t)(0xa0 + index)) return 7;
    }
    for (int index = 0; index < 32; ++index) {
        if (g_tx_original[index] != (uint8_t)(0x10 + index)) return 8;
    }

    reset_case(true);
    priv = (spi_trans_priv_t){.trans = &g_transaction};
    if (setup_priv_desc(&g_host, &priv) != ESP_OK || g_alloc_calls != 0 ||
        priv.buffer_to_send != (const uint32_t *)g_tx_original ||
        priv.buffer_to_rcv != (uint32_t *)g_rx_original) return 9;
    uninstall_priv_desc(&priv);
    if (g_free_calls != 0 || g_copy_calls != 0 || !no_ownership_errors() ||
        !rx_is_sentinel()) return 10;

    return 0;
}
'''

_C_ORIGINAL_FAILURE_SUFFIX = r'''
int main(void) {
    spi_trans_priv_t priv = {};
    reset_case(false);
    g_alloc_fail_at = 1;
    priv.trans = &g_transaction;
    if (setup_priv_desc(&g_host, &priv) != ESP_ERR_NO_MEM) return 1;
    /* The pinned unpatched cleanup performs memcpy(rx, NULL, bytes) here. */
    if (g_null_copy_calls != 1 || g_copy_calls != 1 || !rx_is_sentinel()) return 2;
    if (g_alloc_successes != 0 || g_free_calls != 0 ||
        g_double_free_calls != 0 || g_unexpected_free_calls != 0) return 3;
    if (no_ownership_errors()) return 4;
    return 0;
}
'''


def _extract_function(source, marker):
    start = source.index(marker)
    brace = source.index("{", start)
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start:index + 1]
    raise AssertionError("unterminated production C function: " + marker)


class SpiDmaSetupCleanupTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.compiler = shutil.which("cc") or shutil.which("gcc") or \
            shutil.which("clang")

    def _pinned_source(self):
        idf = Path(os.environ.get("COFFEE_IDF_SOURCE", str(DEFAULT_IDF)))
        if not idf.is_dir():
            self.skipTest("pinned ESP-IDF source is not available")
        revision = subprocess.run(
            ["git", "-C", str(idf), "rev-parse", "HEAD"],
            check=True, capture_output=True, text=True).stdout.strip()
        self.assertEqual(revision, PINNED_IDF_REVISION,
                         "SPI fixtures must come from the pinned ESP-IDF commit")
        return subprocess.run(
            ["git", "-C", str(idf), "show",
             "%s:%s" % (PINNED_IDF_REVISION, SPI_SOURCE.as_posix())],
            check=True, capture_output=True, text=True).stdout

    def _patched_source(self, temp):
        root = Path(temp)
        destination = root / SPI_SOURCE
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_text(self._pinned_source(), encoding="utf-8")
        subprocess.run(["git", "apply", "--unidiff-zero", "--check", str(PATCH)],
                       cwd=root, check=True, capture_output=True, text=True)
        subprocess.run(["git", "apply", "--unidiff-zero", str(PATCH)],
                       cwd=root, check=True, capture_output=True, text=True)
        return destination.read_text(encoding="utf-8")

    @unittest.skipUnless(os.environ.get("COFFEE_IDF_SOURCE"), "requires the firmware SDK")
    def test_firmware_uses_the_same_patch_as_the_fault_matrix(self):
        with tempfile.TemporaryDirectory(prefix="coffee-spi-patch-apply-") as temp:
            actual = Path(os.environ["COFFEE_IDF_SOURCE"]) / SPI_SOURCE
            self.assertEqual(self._patched_source(temp), actual.read_text(encoding="utf-8"))

    def test_fault_matrix_runs_extracted_production_cleanup_functions(self):
        if self.compiler is None:
            self.skipTest("a C compiler is required for production fault injection")
        with tempfile.TemporaryDirectory(prefix="coffee-spi-dma-faults-") as temp:
            source = self._patched_source(temp)
            markers = (
                "static SPI_MASTER_ISR_ATTR void uninstall_priv_desc(",
                "static SPI_MASTER_ISR_ATTR void cleanup_priv_desc_setup(",
                "static SPI_MASTER_ISR_ATTR esp_err_t setup_dma_priv_buffer(",
                "static SPI_MASTER_ISR_ATTR esp_err_t setup_priv_desc(",
            )
            functions = "\n\n".join(_extract_function(source, marker)
                                       for marker in markers)
            translation_unit = Path(temp) / "spi_dma_cleanup_faults.c"
            translation_unit.write_text(
                _C_PREFIX + "\n" + functions + "\n" + _C_SUFFIX,
                encoding="ascii")
            executable = Path(temp) / "spi_dma_cleanup_faults"
            try:
                subprocess.run([
                    self.compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-pointer-to-int-cast",
                    str(translation_unit), "-o", str(executable),
                ], check=True, capture_output=True, text=True)
            except subprocess.CalledProcessError as exc:
                self.fail(exc.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_original_pinned_code_reproduces_null_rx_copy_on_tx_alloc_failure(self):
        if self.compiler is None:
            self.skipTest("a C compiler is required for the regression control")
        with tempfile.TemporaryDirectory(prefix="coffee-spi-dma-original-") as temp:
            source = self._pinned_source()
            markers = (
                "static SPI_MASTER_ISR_ATTR void uninstall_priv_desc(",
                "static SPI_MASTER_ISR_ATTR esp_err_t setup_dma_priv_buffer(",
                "static SPI_MASTER_ISR_ATTR esp_err_t setup_priv_desc(",
            )
            functions = "\n\n".join(_extract_function(source, marker)
                                       for marker in markers)
            translation_unit = Path(temp) / "spi_dma_cleanup_original.c"
            translation_unit.write_text(
                _C_PREFIX + "\n" + functions + "\n" +
                _C_ORIGINAL_FAILURE_SUFFIX, encoding="ascii")
            executable = Path(temp) / "spi_dma_cleanup_original"
            try:
                subprocess.run([
                    self.compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-pointer-to-int-cast",
                    str(translation_unit), "-o", str(executable),
                ], check=True, capture_output=True, text=True)
            except subprocess.CalledProcessError as exc:
                self.fail(exc.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
