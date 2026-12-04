"""Focused wiring checks for opt-in NimBLE ATT receive and link diagnostics."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source


ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / "firmware/native_transport/nimble-att-rx-diagnostic.patch"
DISPATCH_PATCH = ROOT / "firmware/native_transport/nimble-att-dispatch-diagnostic.patch"
TRACE_PATCH = ROOT / "firmware/native_transport/nimble-att-trace-diagnostic.patch"
PINNED_IDF = Path("/private/tmp/coffee-bookoo-native-build-20261021/esp-idf")
ATT_SERVER_SOURCE = (
    "components/bt/host/nimble/nimble/nimble/host/src/ble_att_svr.c"
)
ATT_DISPATCH_SOURCE = (
    "components/bt/host/nimble/nimble/nimble/host/src/ble_att.c"
)
ATT_CMD_SOURCE = (
    "components/bt/host/nimble/nimble/nimble/host/src/ble_att_cmd.c"
)
GATTC_SOURCE = (
    "components/bt/host/nimble/nimble/nimble/host/src/ble_gattc.c"
)
GAP_SOURCE = "components/bt/host/nimble/nimble/nimble/host/src/ble_gap.c"


class BleAttReceiveDiagnosticTests(unittest.TestCase):
    def test_page_serializer_formats_a_maximum_pdu_from_the_production_encoder(self):
        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        marker = "static void att_trace_append_pdu_hex("
        function_start = source.index(marker)
        body_start = source.index("{", function_start)
        depth = 0
        function_end = None
        for index in range(body_start, len(source)):
            if source[index] == "{":
                depth += 1
            elif source[index] == "}":
                depth -= 1
                if depth == 0:
                    function_end = index + 1
                    break
        self.assertIsNotNone(function_end, "production hex encoder is unterminated")
        encoder = source[function_start:function_end]

        payload = bytes((index * 37 + 11) & 0xFF for index in range(527))
        expected = payload.hex()
        harness = f'''#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bookoo_scale_att_trace.h"
typedef struct {{ size_t alloc; size_t len; char *buf; }} vstr_t;
static char *vstr_add_len(vstr_t *vstr, size_t len) {{
    if (vstr->len > vstr->alloc || len > vstr->alloc - vstr->len) {{
        abort();
    }}
    char *result = vstr->buf + vstr->len;
    vstr->len += len;
    return result;
}}
{encoder}
int main(void) {{
    static const char expected[] = "{expected}";
    coffee_scale_att_trace_record_t record = {{0}};
    record.captured_length = COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES;
    for (size_t index = 0; index < record.captured_length; index++) {{
        record.pdu[index] = (uint8_t)(index * 37U + 11U);
    }}
    vstr_t output = {{sizeof(expected), 0, malloc(sizeof(expected))}};
    if (output.buf == NULL) {{
        return 2;
    }}
    att_trace_append_pdu_hex(&output, &record);
    if (output.len != sizeof(expected) - 1 ||
        memcmp(output.buf, expected, output.len) != 0) {{
        return 3;
    }}
    free(output.buf);
    return 0;
}}
'''
        compiler = shutil.which("cc")
        if compiler is None:
            self.skipTest("cc is required for the production page serializer check")
        with tempfile.TemporaryDirectory(prefix="coffee-att-page-") as tmp:
            source_path = Path(tmp) / "att-trace-page-test.c"
            executable = Path(tmp) / "att-trace-page-test"
            source_path.write_text(harness)
            built = subprocess.run(
                [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(ROOT / "firmware/native_transport"),
                 str(source_path), "-o", str(executable)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(executable)], text=True, capture_output=True,
                                 check=False)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_build_flag_is_default_off_and_bad_values_fail_before_build_setup(self):
        build_script = (ROOT / "tools/build-firmware.sh").read_text()
        cmake = (ROOT / "firmware/native_transport/micropython.cmake").read_text()

        self.assertIn("coffee_ble_diag_flag=${COFFEE_BLE_ATT_RX_DIAG:-0}",
                      build_script)
        self.assertIn("COFFEE_BLE_ATT_RX_DIAG must be 0 or 1", build_script)
        self.assertIn("-DCOFFEE_BLE_ATT_RX_DIAG=$coffee_ble_diag_cmake",
                      build_script)
        self.assertIn("nimble-att-dispatch-diagnostic.patch", build_script)
        self.assertIn("nimble-att-trace-diagnostic.patch", build_script)
        self.assertIn('"Enable bounded Bookoo ATT tracing and link diagnostics" OFF',
                      cmake)
        self.assertIn("${CMAKE_BINARY_DIR}/coffee_nimble_att_rx_diag", cmake)
        self.assertIn("host/nimble/nimble/nimble/host/src", cmake)
        self.assertIn("apply --check", cmake)
        self.assertIn("apply --check --unidiff-zero", cmake)
        self.assertIn("Pinned NimBLE ATT diagnostic patch does not apply", cmake)
        self.assertIn("nimble-att-dispatch-diagnostic.patch", cmake)
        self.assertIn("nimble-att-trace-diagnostic.patch", cmake)
        self.assertIn("coffee_ble_diag_att_trace_connection_birth(conn->bhc_handle,",
                      cmake)
        self.assertIn("COFFEE_NIMBLE_ATT_DISPATCH_SOURCE_REPLACED", cmake)
        self.assertIn("COFFEE_NIMBLE_ATT_CMD_SOURCE_REPLACED", cmake)
        self.assertIn("COFFEE_NIMBLE_GATTC_SOURCE_REPLACED", cmake)
        self.assertIn("COFFEE_NIMBLE_GAP_SOURCE_REPLACED", cmake)
        self.assertIn("COFFEE_NIMBLE_GAP_TRACE_PATCHED", cmake)
        self.assertIn("bookoo_scale_att_diag.c", cmake)
        self.assertIn("bookoo_scale_att_trace.c", cmake)
        self.assertIn("bookoo_scale_link_diag.c", cmake)
        diagnostic_block_start = cmake.index("if(COFFEE_BLE_ATT_RX_DIAG)")
        diagnostic_block_end = cmake.index("\nelse()", diagnostic_block_start)
        diagnostic_block = cmake[diagnostic_block_start:diagnostic_block_end]
        self.assertIn("target_compile_definitions(usermod_coffee_ble INTERFACE",
                      diagnostic_block)
        self.assertIn("target_sources(usermod_coffee_ble INTERFACE",
                      diagnostic_block)
        self.assertIn("bookoo_scale_link_diag.c", diagnostic_block)
        for diagnostic_input in (
                "nimble-att-rx-diagnostic.patch",
                "nimble-att-dispatch-diagnostic.patch",
                "nimble-att-trace-diagnostic.patch",
                "ble_gap.c",
                "bookoo_scale_att_trace.c"):
            self.assertIn(diagnostic_input, diagnostic_block)
            self.assertNotIn(diagnostic_input,
                             cmake[:diagnostic_block_start] +
                             cmake[diagnostic_block_end:])
        for diagnostic_input in (
                "nimble-att-rx-diagnostic.patch",
                "nimble-att-dispatch-diagnostic.patch",
                "nimble-att-trace-diagnostic.patch",
                "ble_gap.c",
                "bookoo_scale_att_trace.c"):
            self.assertIn(diagnostic_input, diagnostic_block)
            self.assertNotIn(diagnostic_input,
                             cmake[:diagnostic_block_start] +
                             cmake[diagnostic_block_end:])
        self.assertNotIn("bookoo_scale_att_diag.c",
                         cmake[:diagnostic_block_start] +
                         cmake[diagnostic_block_end:])
        self.assertNotIn("bookoo_scale_link_diag.c",
                         cmake[:diagnostic_block_start] +
                         cmake[diagnostic_block_end:])
        self.assertNotIn("bookoo_scale_att_trace.c",
                         cmake[:diagnostic_block_start] +
                         cmake[diagnostic_block_end:])
        self.assertIn('message(STATUS "Bookoo ATT trace and link diagnostics disabled")',
                      cmake[diagnostic_block_end:])

        with tempfile.TemporaryDirectory(prefix="coffee-att-diag-invalid-") as tmp:
            workspace = Path(tmp) / "must-not-be-created"
            env = os.environ.copy()
            env["COFFEE_BLE_ATT_RX_DIAG"] = "yes"
            result = subprocess.run(
                ["/bin/bash", str(ROOT / "tools/build-firmware.sh"),
                 str(workspace)],
                cwd=ROOT,
                env=env,
                text=True,
                capture_output=True,
                check=False,
            )
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn("COFFEE_BLE_ATT_RX_DIAG must be 0 or 1", result.stderr)
        self.assertFalse(workspace.exists())

    def test_pinned_patch_applies_to_copy_and_captures_before_gap_confirmation(self):
        sdk = Path(os.environ.get("COFFEE_DIAG_IDF_PATH", PINNED_IDF))
        server_source = sdk / ATT_SERVER_SOURCE
        dispatch_source = sdk / ATT_DISPATCH_SOURCE
        att_cmd_source = sdk / ATT_CMD_SOURCE
        gattc_source = sdk / GATTC_SOURCE
        gap_source = sdk / GAP_SOURCE
        sources = (server_source, dispatch_source, att_cmd_source, gattc_source,
                   gap_source)
        if not all(path.is_file() for path in sources):
            self.skipTest("pinned IDF ATT sources are unavailable")
        original_sources = {path: path.read_bytes() for path in sources}

        with tempfile.TemporaryDirectory(prefix="coffee-att-diag-patch-") as tmp:
            server_copy = Path(tmp) / "ble_att_svr.c"
            dispatch_copy = Path(tmp) / "ble_att.c"
            att_cmd_copy = Path(tmp) / "ble_att_cmd.c"
            gattc_copy = Path(tmp) / "ble_gattc.c"
            gap_copy = Path(tmp) / "ble_gap.c"
            shutil.copy2(server_source, server_copy)
            shutil.copy2(dispatch_source, dispatch_copy)
            shutil.copy2(att_cmd_source, att_cmd_copy)
            shutil.copy2(gattc_source, gattc_copy)
            shutil.copy2(gap_source, gap_copy)
            for patch_path in (PATCH, DISPATCH_PATCH, TRACE_PATCH):
                unidiff_zero = ["--unidiff-zero"] if patch_path == TRACE_PATCH else []
                checked = subprocess.run(
                    ["git", "-C", tmp, "apply", "--check", *unidiff_zero,
                     str(patch_path)],
                    text=True,
                    capture_output=True,
                    check=False,
                )
                self.assertEqual(checked.returncode, 0,
                                 checked.stdout + checked.stderr)
                applied = subprocess.run(
                    ["git", "-C", tmp, "apply", *unidiff_zero,
                     str(patch_path)],
                    text=True,
                    capture_output=True,
                    check=False,
                )
                self.assertEqual(applied.returncode, 0,
                                 applied.stdout + applied.stderr)

            server = server_copy.read_text()
            start = server.index("ble_att_svr_rx_notify(uint16_t")
            end = server.index("ble_att_svr_rx_notify_multi(", start)
            handler = server[start:end]
            pullup = handler.index("ble_att_svr_pullup_req_base(rxom")
            pullup_failure = handler.index(
                "coffee_ble_diag_att_notify_pullup_failed(conn_handle, rc)")
            enomem = handler.index("return BLE_HS_ENOMEM", pullup)
            self.assertLess(pullup, pullup_failure)
            self.assertLess(pullup_failure, enomem)
            hook = handler.index("coffee_ble_diag_att_notify_rx(conn_handle, handle)")
            bad_handle = handler.index("if (handle == 0)")
            security = handler.index("ble_hs_cfg.sm_sec_lvl >= 2")
            gap_dispatch = handler.index("ble_gap_notify_rx_event")
            self.assertLess(hook, bad_handle)
            self.assertLess(hook, security)
            self.assertLess(security, gap_dispatch)
            self.assertEqual(handler.count("coffee_ble_diag_att_notify_rx("), 1)
            self.assertNotIn("os_mbuf_copydata", handler[hook:security])

            dispatch_source_text = dispatch_copy.read_text()
            start = dispatch_source_text.index("ble_att_rx_extended_impl(")
            end = dispatch_source_text.index("static int\nble_att_rx(", start)
            extended = dispatch_source_text[start:end]
            opcode_copy = extended.index("os_mbuf_copydata(*om, 0, 1, &op)")
            dispatch_hook = extended.index(
                "coffee_ble_diag_att_dispatch(conn_handle, op)")
            response = extended.index("ble_att_is_response_op(op)")
            lookup = extended.index("ble_att_rx_dispatch_entry_find(op)")
            self.assertLess(opcode_copy, dispatch_hook)
            self.assertLess(dispatch_hook, response)
            self.assertLess(response, lookup)
            table_start = dispatch_source_text.index(
                "static const struct ble_att_rx_dispatch_entry ble_att_rx_dispatch[]")
            table_end = dispatch_source_text.index("};", table_start)
            dispatch_table = dispatch_source_text[table_start:table_end]
            for opcode_handler in ("BLE_ATT_OP_NOTIFY_REQ",
                                   "BLE_ATT_OP_INDICATE_REQ",
                                   "BLE_ATT_OP_NOTIFY_MULTI_REQ",
                                   "ble_att_svr_rx_notify",
                                   "ble_att_svr_rx_indicate",
                                   "ble_att_svr_rx_notify_multi"):
                self.assertIn(opcode_handler, dispatch_table)

            wrapper_start = dispatch_source_text.index(
                "ble_att_rx_extended(uint16_t conn_handle")
            wrapper_end = dispatch_source_text.index(
                "static int\nble_att_rx(", wrapper_start)
            wrapper = dispatch_source_text[wrapper_start:wrapper_end]
            self.assertLess(wrapper.index("coffee_ble_diag_att_trace_rx("),
                            wrapper.index("ble_att_rx_extended_impl("))
            self.assertLess(wrapper.index("ble_att_rx_extended_impl("),
                            wrapper.index("coffee_ble_diag_att_trace_complete("))
            self.assertIn("coffee_ble_diag_att_trace_rx_fault",
                          dispatch_source_text[wrapper_end:])

            tx_source = att_cmd_copy.read_text()
            tx_start = tx_source.index(
                "ble_att_tx_with_conn(struct ble_hs_conn *conn")
            tx_end = tx_source.index("\nint\nble_att_tx(", tx_start)
            tx = tx_source[tx_start:tx_end]
            busy = tx.index("STAILQ_INSERT_TAIL")
            truncate = tx.index("ble_att_truncate_to_mtu(chan, txom)")
            capture = tx.index("coffee_ble_diag_att_trace_tx(")
            send = tx.index("ble_l2cap_tx(conn, chan, txom)")
            complete = tx.index("coffee_ble_diag_att_trace_complete(")
            self.assertLess(busy, truncate)
            self.assertLess(truncate, capture)
            self.assertLess(capture, send)
            self.assertLess(send, complete)
            self.assertIn("conn->bhc_handle, chan->scid, txom", tx)

            gattc_source_text = gattc_copy.read_text()
            timer_start = gattc_source_text.index("ble_gattc_timer(void)")
            timer_end = gattc_source_text.index(
                "/* If there are stalled procedures", timer_start)
            timer = gattc_source_text[timer_start:timer_end]
            self.assertIn("ble_gattc_proc_timeout(proc)", timer)
            self.assertIn("proc->conn_handle, proc->cid", timer)
            self.assertIn("proc->op, BLE_HS_ETIMEOUT", timer)
            self.assertIn("BLE_ERR_REM_USER_CONN_TERM", timer)
            self.assertIn("coffee_ble_diag_gattc_terminate", timer)

            gap_source_text = gap_copy.read_text()
            conditional_stack = []
            for line_number, line in enumerate(gap_source_text.splitlines(), 1):
                directive = re.match(
                    r"^\s*#\s*(if|ifdef|ifndef|endif)\b", line)
                if directive is None:
                    continue
                if directive.group(1) == "endif":
                    self.assertTrue(conditional_stack,
                                    f"unmatched #endif at ble_gap.c:{line_number}")
                    conditional_stack.pop()
                else:
                    conditional_stack.append(line_number)
            self.assertEqual(conditional_stack, [],
                             "unclosed preprocessor conditional in patched ble_gap.c")
            complete_start = gap_source_text.index("ble_gap_rx_conn_complete(")
            complete_end = gap_source_text.index("void\nble_gap_event_connect_call(",
                                                complete_start)
            complete = gap_source_text[complete_start:complete_end]
            insert = complete.index("ble_hs_conn_insert(conn);")
            birth = complete.index(
                "coffee_ble_diag_att_trace_connection_birth(conn->bhc_handle,")
            unlock = complete.index("ble_hs_unlock();", insert)
            birth_end = complete.index("#endif", birth)
            public_event_followup = complete.index("ble_gap_rd_rem_sup_feat_tx(",
                                                  unlock)
            self.assertLess(insert, birth)
            self.assertLess(birth, birth_end)
            self.assertLess(birth_end, unlock)
            self.assertLess(birth, unlock)
            self.assertLess(unlock, public_event_followup)
            birth_guard = complete.rfind(
                "#if defined(COFFEE_BLE_ATT_RX_DIAG)", 0, birth)
            birth_hook = complete[birth_guard:unlock]
            self.assertIn("evt->role == BLE_HCI_LE_CONN_COMPLETE_ROLE_MASTER",
                          birth_hook)
            self.assertIn("(uint32_t)(uintptr_t)conn->bhc_cb_arg", birth_hook)
            self.assertIn("coffee_ble_diag_att_trace_connection_birth(",
                          gap_source_text[:complete_start])
            self.assertIn("__attribute__((weak))", gap_source_text[:complete_start])

        for path, contents in original_sources.items():
            self.assertEqual(path.read_bytes(), contents,
                             f"diagnostic patches changed pinned SDK source {path}")

    def test_readback_is_one_read_only_gatt_operation_after_subscription(self):
        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        start = source.index("static void start_cccd_readback(")
        end = source.index("#endif", start)
        readback = source[start:end]
        self.assertIn("ble_gattc_read(connection, descriptor", readback)
        self.assertIn("!cccd_readback_started", readback)
        self.assertNotIn("ble_gattc_write", readback)
        self.assertNotIn("BOOKOO_PLAIN_TARE", readback)

        subscription = source.index("if (event->subkind == WRITE_SUBSCRIBE)")
        next_write = source.index("if (event->subkind == WRITE_TARE)", subscription)
        branch = source[subscription:next_write]
        self.assertLess(branch.index("submit_scale_quality"),
                        branch.index("start_cccd_readback"))
        self.assertIn("COFFEE_BLE_ATT_RX_DIAG", branch)

    def test_att_counters_survive_reconnect_and_status_is_bounded_metadata(self):
        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        reset_start = source.index("static void reset_gatt_link_status_locked(")
        reset_end = source.index(
            "/* Called by the opt-in NimBLE source patches", reset_start)
        reset = source[reset_start:reset_end]
        self.assertNotIn("att_notify_ingress_count = 0", reset)
        self.assertNotIn("att_rx_diag", reset)

        dispatch_start = source.index("void coffee_ble_diag_att_dispatch(")
        dispatch_end = source.index("void coffee_ble_diag_att_notify_pullup_failed(",
                                   dispatch_start)
        dispatch_hook = source[dispatch_start:dispatch_end]
        self.assertLess(dispatch_hook.index("portENTER_CRITICAL(&owner_mux)"),
                        dispatch_hook.index("coffee_scale_att_rx_diag_dispatch"))
        self.assertLess(dispatch_hook.index("coffee_scale_att_rx_diag_dispatch"),
                        dispatch_hook.index("portEXIT_CRITICAL(&owner_mux)"))
        for forbidden in ("mp_", "ESP_LOG", "printf", "xQueue", "wake_manager"):
            self.assertNotIn(forbidden, dispatch_hook)

        status = source[source.index("mp_obj_t att_rx = mp_obj_new_dict(0);"):
            source.index("put(result, MP_QSTR_cccd_readback_started")]
        for field in ("att_rx_total", "att_rx_notify", "att_rx_indicate",
                      "att_rx_multi_notify", "att_rx_gatt_response",
                      "att_rx_other", "att_rx_notify_pullup_failures",
                      "att_rx_last_connection_handle", "att_rx_last_opcode",
                      "att_rx_last_bucket", "att_rx_pullup_connection_handle",
                      "att_rx_pullup_result"):
            self.assertIn(f"MP_QSTR_{field}", status)
        self.assertIn("put(result, MP_QSTR_att_rx, att_rx)", status)
        self.assertNotIn("payload", status)

        status_object = source[source.index("static mp_obj_t status_object(void)"):
            source.index("static mp_obj_t coffee_ble_status(void)")]
        self.assertNotIn("coffee_scale_link_diag_snapshot", status_object)
        self.assertNotIn("link_diagnostics_object(&", status_object)
        self.assertIn("put(result, MP_QSTR_link_diagnostics, link_status)",
                      status_object)

    def test_trace_hooks_are_callback_safe_and_diagnostics_are_explicit(self):
        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        trace_start = source.index("static int coffee_ble_diag_copy_mbuf(")
        trace_end = source.index("#endif", trace_start)
        trace_hooks = source[trace_start:trace_end]
        for forbidden in ("mp_", "ESP_LOG", "printf", "xQueue", "wake_manager"):
            self.assertNotIn(forbidden, trace_hooks)
        for function in ("coffee_ble_diag_att_trace_rx(",
                         "coffee_ble_diag_att_trace_tx("):
            start = trace_hooks.index(function)
            end = trace_hooks.find("\n}", start)
            body = trace_hooks[start:end]
            first_lock = body.index("portENTER_CRITICAL(&owner_mux)")
            reserve = body.index("coffee_scale_att_trace_reserve_packet")
            first_unlock = body.index("portEXIT_CRITICAL(&owner_mux)")
            copy = body.index("coffee_ble_diag_copy_mbuf(", first_unlock)
            second_lock = body.index("portENTER_CRITICAL(&owner_mux)", first_unlock + 1)
            complete = body.index("coffee_scale_att_trace_complete_copy")
            second_unlock = body.index("portEXIT_CRITICAL(&owner_mux)", second_lock)
            self.assertLess(first_lock, reserve)
            self.assertLess(reserve, first_unlock)
            self.assertLess(first_unlock, copy)
            self.assertLess(copy, second_lock)
            self.assertLess(second_lock, complete)
            self.assertLess(complete, second_unlock)
        self.assertIn("return os_mbuf_copydata(mbuf, 0, (int)length, destination)",
                      trace_hooks)
        self.assertIn("heap_caps_malloc(", source)
        allocation_start = source.index("static bool coffee_ble_att_trace_ensure_storage")
        allocation_end = source.index("static mp_obj_t att_trace_snapshot_object",
                                      allocation_start)
        allocation = source[allocation_start:allocation_end]
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", allocation)
        self.assertNotIn("MALLOC_CAP_INTERNAL", allocation)
        self.assertIn("att_trace_storage_failed = !installed", allocation)
        self.assertIn("return installed", allocation)
        arm_start = source.index("static mp_obj_t coffee_ble_att_trace_arm(")
        arm_end = source.index("static MP_DEFINE_CONST_FUN_OBJ_1(", arm_start)
        arm = source[arm_start:arm_end]
        self.assertIn('"psram_unavailable"', arm)
        self.assertIn("duration_seconds < 1 || duration_seconds > 45", arm)

        page_start = source.index("static mp_obj_t coffee_ble_att_trace_page(")
        page_end = source.index("static MP_DEFINE_CONST_FUN_OBJ_2(", page_start)
        page = source[page_start:page_end]
        self.assertIn("&page_data->record, 1", page)
        self.assertIn("m_new_obj(coffee_ble_att_trace_page_data_t)", page)
        self.assertIn("m_del_obj(coffee_ble_att_trace_page_data_t, page_data)", page)
        self.assertNotIn("mp_obj_new_list", page)
        self.assertIn("coffee_scale_att_trace_page_complete", page)
        self.assertIn("next_cursor == page_data->snapshot.record_count", page)
        self.assertIn("MP_QSTR_at_end", page)
        self.assertIn("MP_QSTR_state", page)
        lock_start = page.index("portENTER_CRITICAL(&owner_mux)")
        unlock = page.index("portEXIT_CRITICAL(&owner_mux)", lock_start)
        self.assertLess(page.index("m_new_obj("), lock_start)
        critical = page[lock_start:unlock]
        for forbidden in ("mp_", "m_new(", "m_del(", "vstr_"):
            self.assertNotIn(forbidden, critical)
        self.assertGreater(page.index("mp_obj_new_dict(0)"), unlock)
        self.assertGreater(page.index("att_trace_record_object(", unlock), unlock)
        record_start = source.index("static mp_obj_t att_trace_record_object(")
        record_end = source.index("static mp_obj_t coffee_ble_att_trace_page(",
                                  record_start)
        record_object = source[record_start:record_end]
        self.assertIn("vstr_init(&hex", record_object)
        self.assertIn("att_trace_append_pdu_hex(&hex, record)", record_object)
        self.assertIn("mp_obj_new_str_from_vstr(&hex)", record_object)
        self.assertNotIn("char hex[", record_object)
        for field in ("truncated", "copy_failed", "result_pending", "no_pdu"):
            self.assertEqual(record_object.count(f"MP_QSTR_{field}"), 1)

        explicit_link = source.index("static mp_obj_t coffee_ble_link_diagnostics(void)")
        explicit_link_end = source.index("#endif", explicit_link)
        self.assertIn("coffee_scale_link_diag_snapshot", source[explicit_link:explicit_link_end])
        self.assertIn("link_diagnostics_object(&snapshot)",
                      source[explicit_link:explicit_link_end])

    def test_birth_hook_validates_pending_generation_and_gap_fallback_is_delayed_confirmation(self):
        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        birth_start = source.index(
            "void coffee_ble_diag_att_trace_connection_birth(")
        birth_end = source.index("uint64_t coffee_ble_diag_att_trace_rx(",
                                 birth_start)
        birth_hook = source[birth_start:birth_end]
        lock = birth_hook.index("portENTER_CRITICAL(&owner_mux)")
        match = birth_hook.index("generation == pending_connection_generation")
        bind = birth_hook.index("coffee_scale_att_trace_bind_birth")
        unlock = birth_hook.index("portEXIT_CRITICAL(&owner_mux)")
        self.assertLess(lock, match)
        self.assertLess(match, bind)
        self.assertLess(bind, unlock)
        self.assertIn("conn_handle != BLE_HS_CONN_HANDLE_NONE", birth_hook)
        self.assertIn("esp_timer_get_time()", birth_hook)
        for forbidden in ("ble_gap_", "ble_hs_", "ble_gattc_", "os_mbuf",
                          "heap_caps", "xQueue", "mp_", "ESP_LOG", "printf"):
            self.assertNotIn(forbidden, birth_hook)

        self.assertIn("connection_birth_at_us", source)
        self.assertIn("MP_QSTR_connection_birth_seen", source)
        self.assertIn("MP_QSTR_connection_birth_at_us", source)
        gap_start = source.index(
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        gap_end = source.index("static int setup_mtu_callback(", gap_start)
        connect_start = source.index("case BLE_GAP_EVENT_CONNECT:", gap_start,
                                     gap_end)
        connect_end = source.index("case BLE_GAP_EVENT_DISCONNECT:", connect_start,
                                   gap_end)
        connect = source[connect_start:connect_end]
        match = connect.index("copy.connection_generation == pending_connection_generation")
        confirmation = connect.index("coffee_scale_att_trace_connected")
        enqueue = connect.index("queue_callback_event(&copy, false)")
        self.assertLess(match, confirmation)
        self.assertLess(confirmation, enqueue)

    def test_gap_bind_and_owner_timer_cover_early_and_idle_events(self):
        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        gap_start = source.index(
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        gap_end = source.index("static int setup_mtu_callback(", gap_start)
        gap = source[gap_start:gap_end]
        connect_start = gap.index("case BLE_GAP_EVENT_CONNECT:")
        disconnect_start = gap.index("case BLE_GAP_EVENT_DISCONNECT:",
                                     connect_start)
        connect = gap[connect_start:disconnect_start]
        self.assertLess(connect.index("coffee_scale_att_trace_connected"),
                        connect.index("queue_callback_event(&copy, false)"))
        disconnect_end = gap.index("case BLE_GAP_EVENT_CONN_UPDATE_REQ",
                                   disconnect_start)
        disconnect = gap[disconnect_start:disconnect_end]
        self.assertLess(disconnect.index("coffee_scale_att_trace_disconnected"),
                        disconnect.index("queue_callback_event(&copy, false)"))

        wait_start = source.index("static TickType_t next_wait_ticks(uint64_t now_us) {")
        wait_end = source.index("static void process_timers(void) {", wait_start)
        wait = source[wait_start:wait_end]
        self.assertIn("coffee_scale_att_trace_next_deadline", wait)
        timer_end = source.index("static void manager_task(void *argument) {",
                                 wait_end)
        timer = source[wait_end:timer_end]
        self.assertIn("coffee_scale_att_trace_expire(&att_trace, now_us)", timer)

    def test_one_shot_probes_are_diagnostic_only_and_report_terminal_state(self):
        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        probe = source.index("static mp_obj_t coffee_ble_probe(")
        probe_end = source.index("#endif", probe)
        probe_body = source[probe:probe_end]
        self.assertIn("\"mtu\"", probe_body)
        self.assertIn("\"command_notifications\"", probe_body)
        self.assertIn("coffee_scale_diag_probe_admit", probe_body)
        self.assertIn("coffee_scale_diag_probe_matches", source)
        self.assertIn("coffee_scale_diag_probe_disconnect", source)
        self.assertIn("ble_gattc_exchange_mtu(connection", source)
        self.assertIn("MP_QSTR_att_mtu", source)
        self.assertIn("diagnostic_att_mtu = gatt.negotiated_mtu", source)
        self.assertNotIn("diagnostic_att_mtu = 23", source)
        self.assertNotIn("diagnostic_att_mtu = event->probe_value", source)
        self.assertIn("MP_QSTR_diagnostic_probe", source)
        self.assertIn("MP_QSTR_probe), MP_ROM_PTR(&coffee_ble_probe_obj)",
                      source)
        self.assertIn("diagnostic_probe_copy.state", source)
        binding = source.index("{ MP_ROM_QSTR(MP_QSTR_probe),")
        binding_guard = source.rfind("#ifdef COFFEE_BLE_ATT_RX_DIAG", 0, binding)
        binding_end = source.index("#endif", binding)
        self.assertGreaterEqual(binding_guard, 0)
        self.assertLess(binding, binding_end)

    def test_command_probe_uses_discovered_range_without_changing_ff11_route(self):
        gatt = (ROOT / "firmware/native_transport/bookoo_scale_gatt.c").read_text()
        begin = gatt.index("int coffee_scale_gatt_command_probe_begin(")
        end = gatt.index("bool coffee_scale_gatt_subscription_result(", begin)
        command_probe = gatt[begin:end]
        self.assertIn("gatt->command_value, gatt->command_end", command_probe)
        self.assertIn("source_value == gatt->command_value", command_probe)
        self.assertIn("gatt->command_cccd", command_probe)
        self.assertIn("ops->write_cccd", command_probe)
        notification_route = gatt[gatt.index(
            "coffee_scale_gatt_notify_route_t coffee_scale_gatt_notification_route("):]
        self.assertIn("attribute != gatt->notify_value", notification_route)
        self.assertNotIn("attribute != gatt->command_value", notification_route)

        source = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
        write = source[source.index("static int gatt_write_cccd("):
            source.index("static void mark_tare_unknown(")]
        self.assertIn("const uint8_t enable_notifications[] = { 0x01, 0x00 }",
                      write)
        self.assertIn("request_id != 0", write)
        self.assertIn("diagnostic_command_write_callback", write)
        self.assertIn("ble_gattc_write_flat(handle, descriptor", write)


if __name__ == "__main__":
    unittest.main()
