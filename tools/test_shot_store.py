"""Compile the production SQLite VFS/store against the pinned real engine."""

from pathlib import Path
import os
import json
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source

from tools.stage_sqlite import stage


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"
SQLITE_STAGE = Path(tempfile.gettempdir()) / "coffee-sqlite-3.54.1"


_SDMMC_RETRY_HARNESS = r'''
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
typedef uint32_t TickType_t;
enum {
    ESP_OK = 0,
    ESP_FAIL = 1,
    ESP_ERR_NO_MEM = 2,
    ESP_ERR_INVALID_ARG = 3,
    ESP_ERR_INVALID_SIZE = 4,
    ESP_ERR_INVALID_STATE = 5,
    ESP_ERR_INVALID_CRC = 6,
    ESP_ERR_TIMEOUT = 7,
    ESP_ERR_INVALID_RESPONSE = 8,
};
#define SCF_CMD_ADTC 0x01U
#define SCF_RSP_R1 0x02U
#define SCF_CMD_READ 0x04U
#define SD_OCR_SDHC_CAP 0x40000000U
#define MMC_WRITE_BLOCK_SINGLE 24U
#define MMC_WRITE_BLOCK_MULTIPLE 25U
#define SDMMC_WRITE_CMD_TIMEOUT_MS 1000U
#define SD_SPI_R2_CARD_LOCKED (1U << 8)
#define configTICK_RATE_HZ 100U
#define pdMS_TO_TICKS(ms) ((TickType_t)((ms) * configTICK_RATE_HZ / 1000U))
#define TAG "sdmmc-retry-test"
#define SOC_SDMMC_PSRAM_DMA_CAPABLE 0
#define MALLOC_CAP_DMA 8
#define MMC_READ_BLOCK_SINGLE 17U
#define MMC_READ_BLOCK_MULTIPLE 18U

static void test_log(const char *tag, const char *format, ...) {
    (void)tag;
    (void)format;
}
#define ESP_LOGE(tag, ...) test_log(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) test_log(tag, __VA_ARGS__)

typedef struct {
    size_t capacity;
    size_t sector_size;
} sdmmc_csd_t;

typedef bool (*check_alignment_fn)(int, const void *, size_t);
typedef struct {
    int slot;
    check_alignment_fn check_buffer_alignment;
    void *dma_aligned_buffer;
} sdmmc_host_t;

typedef struct {
    uint32_t flags;
    uint32_t blklen;
    void *data;
    size_t datalen;
    size_t buflen;
    uint32_t timeout_ms;
    uint32_t opcode;
    uint32_t arg;
    uint32_t response[4];
    esp_err_t error;
} sdmmc_command_t;

typedef struct {
    sdmmc_csd_t csd;
    sdmmc_host_t host;
    uint32_t ocr;
    bool spi;
} sdmmc_card_t;

typedef struct {
    uint32_t opcode, arg, flags, blklen, timeout_ms;
    size_t datalen, buflen;
    const void *data;
    bool initially_zero;
} command_call_t;

static sdmmc_card_t s_card;
static unsigned char s_data[1024];
static esp_err_t s_send_results[8];
static esp_err_t s_status_results[8];
static uint32_t s_status_values[8];
static command_call_t s_calls[8];
static unsigned s_send_calls;
static unsigned s_status_calls;
static unsigned s_written_block_queries;
static TickType_t s_delays[8];
static unsigned s_delay_calls;
static bool s_external;
static unsigned s_dma_allocations;
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static size_t get_chunk_size(const sdmmc_card_t *card) {
    (void)card;
    return 1;
}
static esp_err_t allocate_dma_buf(size_t *size, size_t block, void **buf) {
    (void)size; (void)block; (void)buf;
    ++s_dma_allocations;
    return ESP_ERR_NO_MEM;
}
static size_t heap_caps_get_allocated_size(const void *buffer) {
    (void)buffer;
    return 512U;
}
static bool esp_ptr_external_ram(const void *buffer) {
    (void)buffer;
    return s_external;
}

static bool aligned_buffer(int slot, const void *buffer, size_t length) {
    (void)slot; (void)buffer; (void)length;
    return true;
}
static bool host_is_spi(const sdmmc_card_t *card) { return card->spi; }

static void vTaskDelay(TickType_t ticks) {
    if (s_delay_calls < sizeof(s_delays) / sizeof(s_delays[0]))
        s_delays[s_delay_calls] = ticks;
    ++s_delay_calls;
}

static void reset_case(bool spi) {
    memset(s_send_results, 0, sizeof(s_send_results));
    memset(s_status_results, 0, sizeof(s_status_results));
    memset(s_status_values, 0, sizeof(s_status_values));
    memset(s_calls, 0, sizeof(s_calls));
    memset(s_delays, 0, sizeof(s_delays));
    memset(&s_card, 0, sizeof(s_card));
    s_send_calls = 0U;
    s_status_calls = 0U;
    s_written_block_queries = 0U;
    s_delay_calls = 0U;
    s_external = false;
    s_dma_allocations = 0U;
    s_card.csd.capacity = 1024U;
    s_card.csd.sector_size = 512U;
    s_card.host.slot = 0;
    s_card.host.check_buffer_alignment = aligned_buffer;
    s_card.ocr = SD_OCR_SDHC_CAP;
    s_card.spi = spi;
}

static bool same_call(unsigned a, unsigned b) {
    return s_calls[a].opcode == s_calls[b].opcode &&
           s_calls[a].arg == s_calls[b].arg &&
           s_calls[a].flags == s_calls[b].flags &&
           s_calls[a].blklen == s_calls[b].blklen &&
           s_calls[a].timeout_ms == s_calls[b].timeout_ms &&
           s_calls[a].datalen == s_calls[b].datalen &&
           s_calls[a].buflen == s_calls[b].buflen &&
           s_calls[a].data == s_calls[b].data;
}

esp_err_t sdmmc_send_cmd(sdmmc_card_t *card, sdmmc_command_t *cmd) {
    (void)card;
    if (s_send_calls >= sizeof(s_calls) / sizeof(s_calls[0]))
        return ESP_FAIL;
    const unsigned index = s_send_calls++;
    s_calls[index].opcode = cmd->opcode;
    s_calls[index].arg = cmd->arg;
    s_calls[index].flags = cmd->flags;
    s_calls[index].blklen = cmd->blklen;
    s_calls[index].timeout_ms = cmd->timeout_ms;
    s_calls[index].datalen = cmd->datalen;
    s_calls[index].buflen = cmd->buflen;
    s_calls[index].data = cmd->data;
    s_calls[index].initially_zero = cmd->error == ESP_OK &&
        cmd->response[0] == 0U && cmd->response[1] == 0U &&
        cmd->response[2] == 0U && cmd->response[3] == 0U;
    const esp_err_t result = s_send_results[index];
    cmd->error = result;
    cmd->response[0] = 0xDEADBEEFU;
    cmd->response[1] = 1U;
    cmd->response[2] = 2U;
    cmd->response[3] = 3U;
    return result;
}

esp_err_t sdmmc_send_cmd_send_status(sdmmc_card_t *card, uint32_t *status) {
    (void)card;
    if (s_status_calls >= sizeof(s_status_results) /
                          sizeof(s_status_results[0])) return ESP_FAIL;
    const unsigned index = s_status_calls++;
    *status = s_status_values[index];
    return s_status_results[index];
}

esp_err_t sdmmc_wait_for_idle(sdmmc_card_t *card, uint32_t status) {
    (void)card; (void)status;
    return ESP_OK;
}

esp_err_t sdmmc_send_cmd_num_of_written_blocks(sdmmc_card_t *card,
                                                size_t *written) {
    (void)card;
    ++s_written_block_queries;
    *written = 0U;
    return ESP_OK;
}

/*__PATCHED_SDMMC_WRITE_FUNCTION__*/

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static esp_err_t write_case(size_t start, size_t count) {
    return sdmmc_write_sectors_dma(&s_card, s_data, start, count,
                                    count * 512U);
}

int main(void) {
    for (size_t index = 0; index < sizeof(s_data); ++index)
        s_data[index] = (unsigned char)(index ^ 0x5aU);

    // Exercise the actual public SD wrappers with PSRAM and no available DMA
    // allocation. SPI already stages these pointers in its own block buffer.
    reset_case(true);
    s_external = true;
    CHECK(sdmmc_write_sectors(&s_card, s_data, 12U, 2U) == ESP_OK);
    CHECK(s_dma_allocations == 0U && s_send_calls == 2U);
    CHECK(s_calls[0].data == s_data && s_calls[1].data == s_data + 512U);
    CHECK(s_calls[0].opcode == MMC_WRITE_BLOCK_SINGLE &&
          s_calls[1].arg == 13U && s_calls[1].buflen == 512U);
    reset_case(true);
    s_external = true;
    CHECK(sdmmc_read_sectors(&s_card, s_data, 12U, 2U) == ESP_OK);
    CHECK(s_dma_allocations == 0U && s_send_calls == 2U);
    CHECK(s_calls[0].data == s_data && s_calls[1].data == s_data + 512U);
    CHECK(s_calls[0].opcode == MMC_READ_BLOCK_SINGLE && s_calls[1].arg == 13U);
    reset_case(false);
    s_external = true;
    CHECK(sdmmc_write_sectors(&s_card, s_data, 12U, 1U) == ESP_ERR_NO_MEM);
    CHECK(s_dma_allocations == 1U && s_send_calls == 0U);
    reset_case(false);
    s_external = true;
    CHECK(sdmmc_read_sectors(&s_card, s_data, 12U, 1U) == ESP_ERR_NO_MEM);
    CHECK(s_dma_allocations == 1U && s_send_calls == 0U);

    reset_case(true);
    s_send_results[0] = ESP_ERR_INVALID_CRC;
    s_send_results[1] = ESP_OK;
    CHECK(write_case(17U, 1U) == ESP_OK);
    CHECK(s_send_calls == 2U && s_status_calls == 3U &&
          s_delay_calls == 1U && s_delays[0] == 1U);
    CHECK(s_calls[0].initially_zero && s_calls[1].initially_zero);
    CHECK(same_call(0U, 1U));
    CHECK(s_calls[0].opcode == MMC_WRITE_BLOCK_SINGLE &&
          s_calls[0].arg == 17U && s_calls[0].data == s_data &&
          s_calls[0].datalen == 512U);

    reset_case(true);
    s_send_results[0] = ESP_ERR_INVALID_CRC;
    s_send_results[1] = ESP_ERR_INVALID_CRC;
    s_send_results[2] = ESP_OK;
    CHECK(write_case(29U, 1U) == ESP_OK);
    CHECK(s_send_calls == 3U && s_status_calls == 4U &&
          s_delay_calls == 2U && s_delays[0] == 1U && s_delays[1] == 2U);
    CHECK(s_calls[0].initially_zero && s_calls[1].initially_zero &&
          s_calls[2].initially_zero && same_call(0U, 1U) &&
          same_call(1U, 2U));

    reset_case(true);
    s_send_results[0] = ESP_ERR_INVALID_CRC;
    s_send_results[1] = ESP_ERR_INVALID_CRC;
    s_send_results[2] = ESP_ERR_INVALID_CRC;
    CHECK(write_case(31U, 1U) == ESP_ERR_INVALID_CRC);
    CHECK(s_send_calls == 3U && s_status_calls == 3U &&
          s_delay_calls == 2U && s_delays[0] == 1U && s_delays[1] == 2U);

    reset_case(true);
    s_send_results[0] = ESP_ERR_INVALID_CRC;
    s_status_values[0] = SD_SPI_R2_CARD_LOCKED;
    CHECK(write_case(37U, 1U) == ESP_ERR_INVALID_CRC);
    CHECK(s_send_calls == 1U && s_status_calls == 1U && s_delay_calls == 0U);

    reset_case(true);
    s_send_results[0] = ESP_ERR_INVALID_CRC;
    s_status_results[0] = ESP_ERR_TIMEOUT;
    CHECK(write_case(41U, 1U) == ESP_ERR_INVALID_CRC);
    CHECK(s_send_calls == 1U && s_status_calls == 1U && s_delay_calls == 0U);

    const esp_err_t terminal_errors[] = {
        ESP_ERR_TIMEOUT, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE,
        ESP_ERR_NO_MEM,
    };
    for (size_t index = 0; index <
         sizeof(terminal_errors) / sizeof(terminal_errors[0]); ++index) {
        reset_case(true);
        s_send_results[0] = terminal_errors[index];
        CHECK(write_case(43U, 1U) == terminal_errors[index]);
        CHECK(s_send_calls == 1U && s_delay_calls == 0U);
    }

    reset_case(false);
    s_send_results[0] = ESP_ERR_INVALID_CRC;
    CHECK(write_case(47U, 1U) == ESP_ERR_INVALID_CRC);
    CHECK(s_send_calls == 1U && s_delay_calls == 0U);

    reset_case(true);
    s_send_results[0] = ESP_ERR_INVALID_CRC;
    CHECK(write_case(53U, 2U) == ESP_ERR_INVALID_CRC);
    CHECK(s_send_calls == 1U && s_delay_calls == 1U &&
          s_delays[0] == 1U && s_written_block_queries == 1U);

    reset_case(true);
    CHECK(write_case(61U, 1U) == ESP_OK);
    CHECK(s_send_calls == 1U && s_status_calls == 2U && s_delay_calls == 0U);

    reset_case(true);
    CHECK(write_case(1024U, 1U) == ESP_ERR_INVALID_SIZE);
    CHECK(s_send_calls == 0U && s_delay_calls == 0U);
    puts("PASS single-sector SPI CRC retry");
    return 0;
}
'''


class ShotStoreTests(unittest.TestCase):
    def test_pinned_sdmmc_single_sector_crc_retry_patch_and_behavior(self):
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(c_compiler, "a C compiler is required")
        idf = Path(os.environ.get("COFFEE_SDMMC_IDF_SOURCE",
            os.environ.get("IDF_PATH",
                "/private/tmp/coffee-bookoo-native-build-20261021/esp-idf")))
        if not idf.is_dir():
            self.skipTest("pinned ESP-IDF source is not available for retry patch test")
        expected_revision = json.loads(
            (ROOT / "firmware/runtime.json").read_text())["build_revisions"]["esp_idf"]
        revision = subprocess.run(["git", "-C", str(idf), "rev-parse", "HEAD"],
            check=True, capture_output=True, text=True).stdout.strip()
        self.assertEqual(revision, expected_revision)

        patch = NATIVE / "coffee-sdmmc-single-sector-crc-retry.patch"
        relative = Path("components/sdmmc/sdmmc_cmd.c")
        with tempfile.TemporaryDirectory(prefix="coffee-sdmmc-crc-retry-") as temp:
            root = Path(temp)
            destination = root / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            baseline = subprocess.run(["git", "-C", str(idf), "show",
                "HEAD:" + relative.as_posix()], check=True,
                capture_output=True)
            destination.write_bytes(baseline.stdout)
            subprocess.run(["git", "apply", "--unidiff-zero", "--check",
                            str(patch)], cwd=root, check=True,
                           capture_output=True, text=True)
            subprocess.run(["git", "apply", "--unidiff-zero", str(patch)],
                           cwd=root, check=True, capture_output=True, text=True)
            patched = destination.read_text(encoding="utf-8")
            start = patched.index("esp_err_t sdmmc_write_sectors_dma(")
            end = patched.index("\n}", start) + 2
            function = patched[start:end]
            self.assertIn("coffee_single_crc_retries", function)
            functions = []
            for name in ("sdmmc_write_sectors_dma", "sdmmc_read_sectors_dma",
                         "sdmmc_write_sectors", "sdmmc_read_sectors"):
                start = patched.index("esp_err_t " + name + "(")
                functions.append(patched[start:patched.index("\n}", start) + 2])

            harness = root / "sdmmc_retry_harness.c"
            harness.write_text(_SDMMC_RETRY_HARNESS.replace(
                "/*__PATCHED_SDMMC_WRITE_FUNCTION__*/", "\n".join(functions)),
                encoding="ascii")
            executable = root / "sdmmc_retry_harness"
            built = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-DCOFFEE_SQLITE_VFS_TESTING=1", str(harness),
                "-o", str(executable),
            ], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                                       capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
            self.assertIn("PASS single-sector SPI CRC retry", completed.stdout)

    def test_sqlite_wrapper_skips_qstr_scan_and_compiles_real_engine(self):
        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        sqlite_dir = stage(SQLITE_STAGE)
        wrapper = NATIVE / "coffee_sqlite3.c"
        store_source = read_native_source((NATIVE / "shot_store.cpp"))
        self.assertNotIn("s_lookaside", store_source)
        self.assertIn("SQLITE_DBCONFIG_LOOKASIDE,\n        nullptr,", store_source)
        cmake = (NATIVE / "micropython.cmake").read_text(encoding="utf-8")
        self.assertGreaterEqual(cmake.count("${CMAKE_CURRENT_LIST_DIR}/coffee_sqlite3.c"), 2)
        self.assertNotIn("${CMAKE_CURRENT_LIST_DIR}/sqlite3.c", cmake)
        self.assertNotIn("SQLITE_OS_OTHER", cmake)
        self.assertNotIn("SQLITE_MAX_PAGE_SIZE", cmake)

        qstr_scan = subprocess.run([
            compiler, "-std=c99", "-DNO_QSTR=1", "-E",
            "-I", str(NATIVE), "-I", str(sqlite_dir), str(wrapper),
        ], cwd=ROOT, text=True, capture_output=True, timeout=120)
        self.assertEqual(qstr_scan.returncode, 0,
                         qstr_scan.stdout + qstr_scan.stderr)
        self.assertNotIn("sqlite3_initialize", qstr_scan.stdout)
        self.assertNotIn("sys/mman.h", qstr_scan.stdout)

        engine_contract = [
            ("SQLITE_OS_OTHER", "1"), ("SQLITE_THREADSAFE", "0"),
            ("SQLITE_ENABLE_MEMSYS5", "1"),
            ("SQLITE_WITHOUT_ZONEMALLOC", "1"),
            ("SQLITE_OMIT_WAL", "1"),
            ("SQLITE_OMIT_LOAD_EXTENSION", "1"),
            ("SQLITE_DEFAULT_MEMSTATUS", "0"), ("SQLITE_TEMP_STORE", "3"),
            ("SQLITE_DEFAULT_PAGE_SIZE", "4096"),
            ("SQLITE_MAX_LENGTH", "8192"),
            ("SQLITE_MAX_SQL_LENGTH", "8192"),
        ]
        definitions = [f"-D{name}={value}" for name, value in engine_contract]
        engine_compile = subprocess.run([
            compiler, "-std=c99", "-fsyntax-only",
            "-I", str(sqlite_dir), "-I", str(NATIVE), str(wrapper),
        ], cwd=ROOT, text=True, capture_output=True, timeout=120)
        self.assertEqual(engine_compile.returncode, 0,
                         engine_compile.stdout + engine_compile.stderr)
        engine_macros = subprocess.run([
            compiler, "-std=c99", "-dM", "-E",
            "-I", str(sqlite_dir), "-I", str(NATIVE), str(wrapper),
        ], cwd=ROOT, text=True, capture_output=True, timeout=120)
        self.assertEqual(engine_macros.returncode, 0,
                         engine_macros.stdout + engine_macros.stderr)
        for name, value in engine_contract:
            self.assertIn(f"#define {name} {value}", engine_macros.stdout)
        self.assertIn("#define SQLITE_MAX_PAGE_SIZE 65536", engine_macros.stdout)

        with tempfile.TemporaryDirectory(prefix="coffee-sqlite-idf-assert-",
                                         dir="/tmp") as fixture:
            fixture = Path(fixture)
            (fixture / "sdkconfig.h").write_text(
                "#ifndef TEST_SDKCONFIG_H\n#define TEST_SDKCONFIG_H\n"
                "#define CONFIG_COMPILER_ASSERT_NDEBUG_EVALUATE 1\n"
                "#endif\n", encoding="utf-8")
            (fixture / "assert.h").write_text(
                "#include <sdkconfig.h>\n"
                "#include_next <assert.h>\n"
                "#undef assert\n"
                "#if defined(NDEBUG) && CONFIG_COMPILER_ASSERT_NDEBUG_EVALUATE\n"
                "#define assert(__e) ((void)(__e))\n"
                "#elif defined(NDEBUG)\n"
                "#define assert(__e) ((void)0)\n"
                "#else\n"
                "#define assert(__e) ((void)(__e))\n"
                "#endif\n", encoding="utf-8")
            target_flags = [
                compiler, "-std=c99", "-fsyntax-only", "-DESP_PLATFORM=1",
                "-I", str(fixture), "-I", str(sqlite_dir),
            ]
            unwrapped = subprocess.run(
                [*target_flags, *definitions, str(sqlite_dir / "sqlite3.c")],
                cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertNotEqual(unwrapped.returncode, 0,
                                "negative control must reproduce IDF assert failure")
            self.assertIn("sqlite3PcachePageSanity", unwrapped.stderr)
            self.assertIn("nPage", unwrapped.stderr)

            target_wrapper = subprocess.run(
                [*target_flags, "-I", str(NATIVE), str(wrapper)],
                cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(target_wrapper.returncode, 0,
                             target_wrapper.stdout + target_wrapper.stderr)

    def test_esp_vfs_sleep_uses_tick_safe_task_delay(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler, "a C++ host compiler is required")
        self.assertIsNotNone(c_compiler, "a C host compiler is required")
        sqlite_dir = stage(SQLITE_STAGE)
        with tempfile.TemporaryDirectory(prefix="coffee-vfs-idf-sleep-",
                                         dir="/tmp") as work:
            work = Path(work)
            fake = work / "idf"
            headers = {
                "sdkconfig.h":
                    "#ifndef TEST_SDKCONFIG_H\n#define TEST_SDKCONFIG_H\n"
                    "#define CONFIG_COMPILER_ASSERT_NDEBUG_EVALUATE 1\n"
                    "#endif\n",
                "assert.h":
                    "#include <sdkconfig.h>\n"
                    "#include_next <assert.h>\n"
                    "#undef assert\n"
                    "#if defined(NDEBUG) && CONFIG_COMPILER_ASSERT_NDEBUG_EVALUATE\n"
                    "#define assert(__e) ((void)(__e))\n"
                    "#elif defined(NDEBUG)\n"
                    "#define assert(__e) ((void)0)\n"
                    "#else\n"
                    "#define assert(__e) ((void)(__e))\n"
                    "#endif\n",
                "esp_random.h":
                    "#include <stddef.h>\n"
                    "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
                    "void esp_fill_random(void *buffer, size_t length);\n"
                    "#ifdef __cplusplus\n}\n#endif\n",
                "freertos/FreeRTOS.h":
                    "#ifndef TEST_FREERTOS_H\n#define TEST_FREERTOS_H\n"
                    "#include <stdint.h>\n"
                    "typedef uint32_t TickType_t;\n"
                    "#define configTICK_RATE_HZ 100\n"
                    "#endif\n",
                "freertos/task.h":
                    "#include \"freertos/FreeRTOS.h\"\n"
                    "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
                    "void vTaskDelay(TickType_t ticks);\n"
                    "#ifdef __cplusplus\n}\n#endif\n",
            }
            for relative, contents in headers.items():
                destination = fake / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_text(contents, encoding="utf-8")

            driver = work / "test_vfs_sleep.cpp"
            driver.write_text(r'''#include "coffee_sqlite_vfs.h"
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

static TickType_t delayed_ticks;
extern "C" void vTaskDelay(TickType_t ticks) { delayed_ticks = ticks; }
extern "C" void esp_fill_random(void *buffer, size_t length) {
    memset(buffer, 0, length);
}

static bool check_sleep(sqlite3_vfs *vfs, int request, TickType_t ticks,
                        int minimum_reported) {
    delayed_ticks = 0;
    int reported = vfs->xSleep(vfs, request);
    if (delayed_ticks != ticks || reported != minimum_reported ||
        reported < request) {
        fprintf(stderr, "sleep %d us: ticks=%u reported=%d\n", request,
                static_cast<unsigned>(delayed_ticks), reported);
        return false;
    }
    return true;
}

int main() {
    if (coffee_sqlite_vfs_register() != SQLITE_OK) return 1;
    sqlite3_vfs *vfs = sqlite3_vfs_find("coffee");
    if (vfs == nullptr || vfs->xSleep == nullptr) return 2;
    if (!check_sleep(vfs, 0, 0, 0) ||
        !check_sleep(vfs, 1, 2, 10000) ||
        !check_sleep(vfs, 5000, 2, 10000) ||
        !check_sleep(vfs, 10000, 2, 10000) ||
        !check_sleep(vfs, 10001, 3, 20000) ||
        !check_sleep(vfs, 20000, 3, 20000)) return 3;
    puts("PASS ESP-IDF VFS tick sleep contract");
    return 0;
}
''', encoding="utf-8")

            sqlite_object = work / "sqlite3.o"
            vfs_object = work / "coffee_sqlite_vfs.o"
            executable = work / "test-vfs-sleep"
            includes = ["-I", str(fake), "-I", str(sqlite_dir),
                        "-I", str(NATIVE)]
            built = subprocess.run([
                c_compiler, "-std=c99", "-DESP_PLATFORM=1", *includes,
                "-c", str(NATIVE / "coffee_sqlite3.c"), "-o",
                str(sqlite_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            built = subprocess.run([
                compiler, "-std=c++11", "-D_POSIX_C_SOURCE=200809L",
                "-DESP_PLATFORM=1", "-Wall", "-Wextra", "-Werror",
                *includes, "-c", str(NATIVE / "coffee_sqlite_vfs.cpp"),
                "-o", str(vfs_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                *includes, str(driver), str(sqlite_object), str(vfs_object),
                "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS ESP-IDF VFS tick sleep contract", result.stdout)

    def test_portable_recorder_behavior(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler, "a C++ host compiler is required")
        with tempfile.TemporaryDirectory(prefix="coffee-shot-recorder-",
                                         dir="/tmp") as work:
            executable = Path(work) / "test-shot-recorder"
            command = [
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE),
                str(ROOT / "tools" / "native_transport" /
                    "test_shot_recorder.cpp"),
                str(NATIVE / "shot_recorder.cpp"), "-o", str(executable),
            ]
            built = subprocess.run(command, cwd=ROOT, text=True,
                                   capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS portable five-cycle", result.stdout)

    def test_automatic_recorder_and_real_store_scenario(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler, "a C++ host compiler is required")
        self.assertIsNotNone(c_compiler, "a C host compiler is required")
        sqlite_dir = stage(SQLITE_STAGE)
        with tempfile.TemporaryDirectory(prefix="coffee-shot-e2e-",
                                         dir="/tmp") as work:
            work = Path(work)
            sqlite_object = work / "sqlite3.o"
            scale_object = work / "bookoo_scale.o"
            temperature_object = work / "temperature_learning.o"
            pressure_object = work / "pressure_sensor.o"
            executable = work / "test-shot-e2e"
            definitions = [
                "-DSQLITE_OS_OTHER=1", "-DSQLITE_THREADSAFE=0",
                "-DSQLITE_ENABLE_MEMSYS5=1", "-DSQLITE_WITHOUT_ZONEMALLOC=1",
                "-DSQLITE_OMIT_WAL=1", "-DSQLITE_OMIT_LOAD_EXTENSION=1",
                "-DSQLITE_DEFAULT_MEMSTATUS=0", "-DSQLITE_TEMP_STORE=3",
                "-DSQLITE_DEFAULT_PAGE_SIZE=4096", "-DSQLITE_MAX_PAGE_SIZE=4096",
                "-DSQLITE_MAX_LENGTH=8192", "-DSQLITE_MAX_SQL_LENGTH=8192",
            ]
            built = subprocess.run([
                c_compiler, "-std=c99", "-D_POSIX_C_SOURCE=200809L",
                *definitions, "-I", str(sqlite_dir), "-c",
                str(sqlite_dir / "sqlite3.c"), "-o", str(sqlite_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            scale_built = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-c", str(NATIVE / "bookoo_scale.c"),
                "-o", str(scale_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(scale_built.returncode, 0,
                             scale_built.stdout + scale_built.stderr)
            temperature_built = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-c",
                str(NATIVE / "temperature_learning.c"),
                "-o", str(temperature_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(temperature_built.returncode, 0,
                             temperature_built.stdout + temperature_built.stderr)
            pressure_built = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-c", str(NATIVE / "pressure_sensor.c"),
                "-o", str(pressure_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(pressure_built.returncode, 0,
                             pressure_built.stdout + pressure_built.stderr)
            data_plane_source = read_native_source("data_plane.cpp")
            history_close_start = data_plane_source.index(
                "bool shot_store_event_closes_history(")
            history_close_end = data_plane_source.index(
                "bool shot_loss_matches_event(", history_close_start)
            history_revision_start = data_plane_source.index(
                "void shot_history_revision_advance() {")
            fit_start = data_plane_source.index(
                "static bool __attribute__((noinline)) temperature_fit_page(")
            fit_temperature_end = data_plane_source.index(
                "void shot_history_revision_advance() {", fit_start)
            process_start = data_plane_source.index(
                "__attribute__((noinline))\nbool process_shot_store_event(",
                fit_start)
            process_end = data_plane_source.index(
                "__attribute__((noinline))\nbool process_shot_loss_latch(",
                process_start)
            fit_helpers = data_plane_source[
                history_close_start:history_close_end] + \
                data_plane_source[fit_start:fit_temperature_end] + \
                data_plane_source[history_revision_start:process_end]
            fit_types = '#include "shot_storage.hpp"\n'
            fit_support = r'''
#include "coffee_text.h"
static ShotStorage storage = {};
static bool s_temperature_learning_reset_unresolved = false;
static bool s_temperature_learning_loaded = false;
static coffee_temperature_learning_state_t s_temperature_learning_state = {};
static uint32_t s_shot_admission_dropped = 0;
static coffee_data_plane_status_t s_status = {};
static coffee_machine_snapshot_t s_snapshot = {};
static uint32_t s_test_history_wakes = 0;
static bool s_test_e2e_tail_open_seen = false;
static bool s_test_e2e_tail_revision_seen = false;
static int s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static bool shot_loss_snapshot(coffee_shot_loss_t *) { return false; }
static bool shot_loss_matches_event(const coffee_shot_loss_t &,
                                    const coffee_shot_event_t &) {
    return false;
}
static bool process_shot_loss_snapshot(ShotStorage &, const coffee_shot_loss_t &) {
    return false;
}
void coffee_data_plane_control_owner_wake_ui() { ++s_test_history_wakes; }
static void shot_store_failed(ShotStorage &, const coffee_shot_event_t &, int) {}
static void set_temperature_learning_status(
    const coffee_temperature_learning_state_t *state, bool loaded,
    const char *error) {
    (void)error;
    if (state != nullptr) s_temperature_learning_state = *state;
    s_temperature_learning_loaded = loaded;
}
'''
            fit_bridge = r'''
int coffee_data_plane_process_shot_event(
        coffee_shot_store_t *store, const coffee_shot_event_t *event,
        coffee_temperature_learning_state_t *state) {
    if (store == nullptr || event == nullptr || state == nullptr) return -1;
    const uint32_t revision_before = s_status.shot_history_revision;
    storage.db = *store;
    s_temperature_learning_state = *state;
    coffee_shot_event_t queued = *event;
    const bool processed = process_shot_store_event(storage, queued);
    while (storage.fit_pending) temperature_fit_after_close(storage);
    if (strcmp(event->start.id, "e2e-shot-1") == 0) {
        if (event->type == COFFEE_SHOT_EVENT_SAMPLE ||
            (event->type == COFFEE_SHOT_EVENT_TERMINAL &&
             event->scale_metrics.has_scale_tail_reason &&
             event->scale_metrics.scale_tail_reason ==
                COFFEE_SHOT_SCALE_TAIL_OPEN)) {
            if (!processed || s_status.shot_history_revision != revision_before)
                return 0;
            if (event->type == COFFEE_SHOT_EVENT_TERMINAL)
                s_test_e2e_tail_open_seen = true;
        } else if (event->type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
                   event->scale_metrics.has_scale_tail_end &&
                   event->scale_metrics.scale_tail_reason !=
                       COFFEE_SHOT_SCALE_TAIL_OPEN) {
            if (!processed || !s_test_e2e_tail_open_seen ||
                s_status.shot_history_revision == revision_before)
                return 0;
            s_test_e2e_tail_revision_seen = true;
        }
    }
    *store = storage.db;
    *state = s_temperature_learning_state;
    return processed ? 1 : 0;
}
bool coffee_data_plane_history_revision_witness() {
    return s_test_e2e_tail_open_seen && s_test_e2e_tail_revision_seen &&
        s_test_history_wakes != 0 &&
        s_snapshot.shot_history_revision == s_status.shot_history_revision;
}
'''
            e2e_source = (ROOT / "tools" / "native_transport" /
                          "test_shot_e2e.cpp").read_text(encoding="utf-8")
            source_file = work / "test-shot-e2e-production-fit.cpp"
            source_file.write_text(e2e_source + fit_types + fit_support + fit_helpers +
                                  fit_bridge, encoding="utf-8")
            command = [
                compiler, "-std=c++11", "-D_POSIX_C_SOURCE=200809L",
                "-D_DARWIN_C_SOURCE=1", "-DCOFFEE_SQLITE_VFS_TESTING=1",
                "-Wall", "-Wextra", "-Werror",
                "-I", str(sqlite_dir), "-I", str(NATIVE),
                str(source_file),
                str(NATIVE / "shot_recorder.cpp"),
                str(NATIVE / "shot_store.cpp"),
                str(NATIVE / "shot_json.cpp"),
                str(NATIVE / "coffee_sqlite_vfs.cpp"), str(scale_object),
                str(temperature_object), str(pressure_object),
                str(sqlite_object),
                "-o", str(executable),
            ]
            built = subprocess.run(command, cwd=ROOT, text=True,
                                   capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS automatic recorder to real SQLite", result.stdout)

    def test_real_sqlite_store_vfs_and_recovery(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler, "a C++ host compiler is required")
        self.assertIsNotNone(c_compiler, "a C host compiler is required")
        sqlite_dir = stage(SQLITE_STAGE)
        with tempfile.TemporaryDirectory(prefix="coffee-shot-store-",
                                         dir="/tmp") as work:
            work = Path(work)
            sqlite_object = work / "sqlite3.o"
            temperature_object = work / "temperature_learning.o"
            executable = work / "test-shot-store"
            definitions = [
                "-DSQLITE_OS_OTHER=1",
                "-DSQLITE_THREADSAFE=0",
                "-DSQLITE_ENABLE_MEMSYS5=1",
                "-DSQLITE_WITHOUT_ZONEMALLOC=1",
                "-DSQLITE_OMIT_WAL=1",
                "-DSQLITE_OMIT_LOAD_EXTENSION=1",
                "-DSQLITE_DEFAULT_MEMSTATUS=0",
                "-DSQLITE_TEMP_STORE=3",
                "-DSQLITE_DEFAULT_PAGE_SIZE=4096",
                "-DSQLITE_MAX_PAGE_SIZE=4096",
                "-DSQLITE_MAX_LENGTH=8192",
                "-DSQLITE_MAX_SQL_LENGTH=8192",
            ]
            compile_sqlite = [
                c_compiler, "-std=c99", "-D_POSIX_C_SOURCE=200809L",
                *definitions, "-I", str(sqlite_dir), "-c",
                str(sqlite_dir / "sqlite3.c"), "-o", str(sqlite_object),
            ]
            built = subprocess.run(compile_sqlite, cwd=ROOT, text=True,
                                   capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            temperature_built = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-c",
                str(NATIVE / "temperature_learning.c"),
                "-o", str(temperature_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(temperature_built.returncode, 0,
                             temperature_built.stdout + temperature_built.stderr)
            command = [
                compiler, "-std=c++11", "-D_POSIX_C_SOURCE=200809L",
                "-D_DARWIN_C_SOURCE=1",
                "-DCOFFEE_SQLITE_VFS_TESTING=1", "-Wall", "-Wextra", "-Werror",
                "-DCOFFEE_SHOT_STORE_TESTING=1",
                "-I", str(sqlite_dir), "-I", str(NATIVE),
                str(ROOT / "tools" / "native_transport" / "test_shot_store.cpp"),
                str(NATIVE / "shot_store.cpp"),
                str(NATIVE / "shot_json.cpp"),
                str(NATIVE / "coffee_sqlite_vfs.cpp"), str(sqlite_object),
                str(temperature_object),
                "-o", str(executable),
            ]
            built = subprocess.run(command, cwd=ROOT, text=True,
                                   capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS real SQLite TEMP staging", result.stdout)
            statistics_steps = next(
                line.split(":", 1)[1] for line in result.stdout.splitlines()
                if line.startswith("STATISTICS_VM_STEPS:"))
            first_steps, deep_steps = (
                int(value) for value in statistics_steps.split())
            self.assertLessEqual(deep_steps, first_steps * 2 + 100)
            print("PROFILE statistics page SQLite VM steps first=%d deep=%d host-only" %
                  (first_steps, deep_steps))
            startup_read_bytes = int(next(line.split(":", 1)[1]
                for line in result.stdout.splitlines()
                if line.startswith("STARTUP_RECIPE_READ_BYTES:")))
            print("PROFILE startup selected-recipe read bytes=%d host-only" %
                  startup_read_bytes)
            self.assertIn("PASS VFS primary error scope", result.stdout)
            self.assertIn("PASS 2 MiB SQLite heap, 64-page cache, large recording and OOM recovery",
                          result.stdout)
            small_page = next(line.split(":", 1)[1]
                for line in result.stdout.splitlines()
                if line.startswith("SMALL_SCALE_PAGE_JSON:"))
            decoded_small_page = json.loads(small_page)
            self.assertEqual(decoded_small_page["offset"], 0)
            self.assertEqual(decoded_small_page["next_offset"],
                             len(decoded_small_page["items"]))
            self.assertGreater(decoded_small_page["next_offset"], 0)
            self.assertLess(decoded_small_page["next_offset"], 16)
            self.assertFalse(decoded_small_page["eof"])

            columns_sample = json.loads(next(line.split(":", 1)[1]
                for line in result.stdout.splitlines()
                if line.startswith("COLUMNS_SAMPLE_PAGE_JSON:")))
            self.assertEqual(columns_sample["items"], [[
                0, 1000000, 1540000, 5, 93.25, 0, 5, 50, 4, None, 0]])
            from firmware.connection_core import SHOT_RECORDING_PRESSURE_COLUMNS
            pressure = json.loads(next(line.split(":", 1)[1]
                for line in result.stdout.splitlines()
                if line.startswith("COLUMNS_PRESSURE_PAGE_JSON:")))
            kind, *values = pressure["items"][0]
            self.assertEqual(kind, "quality")
            fault = dict(zip(SHOT_RECORDING_PRESSURE_COLUMNS[kind], values, strict=True))
            self.assertEqual((fault["reason"], fault["i2c_operation"], fault["i2c_error_code"]),
                             ("i2c_error", "start_conversion", -1))
            columns_scale = json.loads(next(line.split(":", 1)[1]
                for line in result.stdout.splitlines()
                if line.startswith("COLUMNS_SCALE_PAGE_JSON:")))
            scale_columns = {
                "sample": ["event_sequence", "received_us",
                    "connection_generation", "scale_sequence", "address_type",
                    "address", "quality_flags", "loss_first_received_us",
                    "loss_last_received_us", "weight_cg", "filtered_weight_cg",
                    "reported_flow_cg_s", "scale_timer_ms", "display_unit_code",
                    "battery_percent", "smoothing", "raw_byte_18"],
                "quality": ["event_sequence", "received_us",
                    "connection_generation", "scale_sequence", "address_type",
                    "address", "quality_flags", "loss_first_received_us",
                    "loss_last_received_us", "reason", "count", "request_id",
                    "detail_status"],
            }
            scale_rows = columns_scale["items"]
            self.assertEqual([row[0] for row in scale_rows], ["sample", "quality"])
            sample_values = dict(zip(scale_columns["sample"], scale_rows[0][1:]))
            quality_values = dict(zip(scale_columns["quality"], scale_rows[1][1:]))
            self.assertEqual(sample_values["weight_cg"], -230)
            self.assertIsNone(sample_values["loss_first_received_us"])
            self.assertIsNone(sample_values["loss_last_received_us"])
            self.assertNotIn("reason", sample_values)
            self.assertEqual(quality_values["reason"], "disconnect")
            self.assertEqual(quality_values["count"], 1)
            self.assertNotIn("weight_cg", quality_values)
            limited_columns = json.loads(next(line.split(":", 1)[1]
                for line in result.stdout.splitlines()
                if line.startswith("COLUMNS_LIMITED_PAGE_JSON:")))
            self.assertEqual(limited_columns["offset"], 7)
            self.assertEqual(len(limited_columns["items"]),
                             limited_columns["next_offset"] - 7)
            self.assertGreater(limited_columns["next_offset"], 7)
            self.assertLess(limited_columns["next_offset"], 7 + 256)
            self.assertFalse(limited_columns["eof"])
            for line in result.stderr.splitlines():
                if line.startswith("PROFILE "):
                    print(line)


if __name__ == "__main__":
    unittest.main()
