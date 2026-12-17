import io
import json
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import read_native_source
from pathlib import Path
from unittest.mock import patch

from tools.fetch_flow_debug import SNAPSHOT, decode, fetch
from tools.fit_pressure_response import captured_samples, examples, report


class FlowDebugFetcherTests(unittest.TestCase):
    def test_shadow_scoring_interpolates_in_stage_and_rejects_gaps(self):
        events = [{"kind": 1}]
        # A linear rise at 2 bar/s. The only complete 500 ms forecast
        # after a slope observation falls between the 600 and 800 ms samples.
        for ms in (0, 200, 400, 600, 800, 1400, 1600, 1800, 2000):
            events.append({"kind": 2, "data": {
                "pressure_received_us": ms * 1000, "pressure_mbar": 2000 + 2 * ms,
                "flags_set": ["pressure_valid", "pressure_ramp", "acknowledged"],
                "predicted_flow_g_s": 1.1, "forecast_bar": 3.5,
                "stage": 1 if ms < 1800 else 2}})
        events.append({"kind": 4})
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "ramp.jsonl"
            path.write_text("".join(json.dumps(dict(row, sequence=i)) + "\n"
                                    for i, row in enumerate(events)))
            result = report([list(examples(captured_samples(path), 300000))])
        self.assertEqual(result["shadow_windows"], 1)
        self.assertAlmostEqual(result["shadow_mae_bar"], 0.1)
        self.assertAlmostEqual(result["shadow_constant_mae_bar"], 1.0)

    def test_capture_preference_production_load_save_and_restore(self):
        root = Path(__file__).resolve().parents[1]
        native = root / "firmware/native_transport"
        source = read_native_source((native / "coffee_uart.c"))
        loader_start = source.index("static bool flow_debug_capture_enabled;")
        loader_end = source.index("// Only raw diagnostic log admission", loader_start)
        api_start = source.index("static mp_obj_t coffee_uart_flow_debug_capture_settings(")
        api_end = source.index("\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(", api_start)
        with tempfile.TemporaryDirectory(prefix="coffee-flow-settings-") as work:
            directory = Path(work)
            (directory / "flow_debug_settings_bridge.inc").write_text(
                source[loader_start:loader_end] + source[api_start:api_end])
            binary = directory / "settings"
            built = subprocess.run([shutil.which("cc"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-I", str(native), "-I", str(directory),
                str(root / "tools/native_transport/test_flow_debug_settings.c"),
                "-o", str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=5)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_production_wire_records_decode_to_named_units(self):
        root = Path(__file__).resolve().parents[1]
        native = root / "firmware/native_transport"
        from tools.stage_sqlite import stage
        sqlite = stage(Path(tempfile.gettempdir()) / "coffee-sqlite-3.54.1")
        harness = r'''
#include "pump_flow_debug.h"
#include <stdio.h>
#include <string.h>
static void emit(const void *payload, size_t size) {
    const unsigned char *bytes = static_cast<const unsigned char *>(payload);
    for (size_t index = 0; index < size; ++index) printf("%02x", bytes[index]);
    puts("");
}
int main(int argc, char **argv) {
    coffee_shot_store_t db = {};
    if (argc != 2 || coffee_shot_store_open(&db, argv[1])) return 1;
    coffee_shot_event_t e = {};
    strcpy(e.start.id, "wire");
    strcpy(e.start.recipe_id, "unspecified");
    strcpy(e.start.runtime_id, "machine");
    strcpy(e.start.firmware_revision, "firmware");
    strcpy(e.start.profile_revision, "profile");
    e.start.recipe_revision = e.start.metric_definition_revision = 1;
    e.start.start_monotonic_us = e.start.admission_monotonic_us = e.event_at_us = 1000000;
    e.start.start_utc_us = 1760000000000000LL;
    e.type = COFFEE_SHOT_EVENT_START;
    e.sequence = 1;
    if (coffee_shot_store_apply_event(&db, &e)) return 2;
    e.type = COFFEE_SHOT_EVENT_TERMINAL;
    e.sequence = e.expected_sequence = 2;
    e.terminal_status = COFFEE_SHOT_COMPLETE;
    e.event_at_us += COFFEE_SHOT_MINIMUM_DURATION_US;
    if (coffee_shot_store_apply_event(&db, &e)) return 3;
    coffee_pump_flow_debug_slot_t slot = {};
    slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_READY;
    slot.next_sequence = 3;
    slot.end_snapshot_valid = slot.decision_count = slot.command_count = 1;
    slot.dropped_decisions = 3;
    slot.dropped_commands = 4;
    auto &snapshot = slot.start_snapshot;
    strcpy(snapshot.shot_id, "wire");
    snapshot.format_version = 1; snapshot.flags = 3;
    strcpy(snapshot.runtime_id, "native-runtime");
    snapshot.settings.drive_exponent = 2.4f;
    snapshot.settings.pressure_coefficient_per_bar = 0.14f;
    snapshot.settings.delay_ms = 2367;
    snapshot.model.flow_valid = 1;
    snapshot.model.flow_cg_s[9] = 995;
    snapshot.posterior.covariance_nn = 0.5f;
    snapshot.posterior.delay_log_evidence[20] = -3.0f;
    slot.end_snapshot = snapshot;
    auto &decision = slot.decisions[0];
    decision.sequence = 1; decision.pressure_mbar = 7200;
    decision.weight_cg = 1234; decision.reported_flow_cg_s = 133;
    decision.target_flow_g_s = 1.333f; decision.desired_percent = 58;
    decision.flags = COFFEE_PUMP_FLOW_DEBUG_STAGED | COFFEE_PUMP_FLOW_DEBUG_PRESSURE_RAMP;
    decision.stage = 2;
    decision.profile_pump = 3;
    decision.forecast_bar = 6.25f;
    decision.preview_bar = 5.5f;
    decision.shadow_drive_percent = 54.5f;
    decision.flow_error_percent = -13;
    auto &command = slot.commands[0];
    command.sequence = 2; command.sent_us = 1000000;
    command.acknowledged_us = command.finished_us = 1001700;
    command.percent = 58; command.result = COFFEE_PUMP_FLOW_DEBUG_COMMAND_ACK;
    if (coffee_shot_store_flow_debug_write(&db, &slot)) return 4;
    coffee_pump_flow_debug_page_t page = {};
    if (coffee_shot_store_flow_debug_page(&db, "wire", 0, 4, &page) ||
        page.count != 4 || !page.eof) return 5;
    for (unsigned i = 0; i < 4; ++i) {
        const auto &record = page.records[i];
        if (record.kind != i + 1 || record.sequence != i) return 6;
        emit(record.payload, record.payload_length);
    }
    coffee_shot_store_close(&db);
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-flow-wire-") as work:
            directory = Path(work)
            path, binary = directory / "wire.cpp", directory / "wire"
            path.write_text(harness)
            engine = directory / "sqlite.o"
            subprocess.run(["cc", "-std=c99", "-D_POSIX_C_SOURCE=200809L", "-I", sqlite,
                            "-c", native / "coffee_sqlite3.c", "-o", engine], check=True)
            subprocess.run(["c++", "-std=c++17", "-D_POSIX_C_SOURCE=200809L",
                            "-D_DARWIN_C_SOURCE=1", "-I", sqlite, "-I", native, path,
                            native / "shot_store.cpp", native / "coffee_sqlite_vfs.cpp",
                            engine, *rust_link_args(feature="sqlite-host"), "-o", binary],
                           check=True)
            payloads = subprocess.check_output(
                [binary, directory / "wire.db"], text=True, timeout=5).splitlines()
        records = [decode({"kind": kind, "version": 1, "sequence": index,
                           "payload_hex": payload})["data"]
                   for index, (kind, payload) in enumerate(zip((1, 2, 3, 4), payloads))]
        self.assertEqual(records[0]["runtime_id"], "native-runtime")
        self.assertEqual(records[0]["delay_ms"], 2367)
        self.assertEqual(records[0]["flow_curve_cg_s"][-1], 995)
        self.assertEqual(records[0]["dropped_decisions"], 0)
        self.assertEqual(records[3]["dropped_decisions"], 3)
        self.assertEqual(records[3]["dropped_commands"], 4)
        self.assertEqual(records[0]["covariance_nn"], 0.5)
        self.assertEqual(records[0]["delay_log_evidence"][-1], -3.0)
        self.assertEqual(records[1]["pressure_mbar"], 7200)
        self.assertEqual(records[1]["weight_cg"], 1234)
        self.assertEqual(records[1]["desired_percent"], 58)
        self.assertEqual(records[1]["flow_error_percent"], -13)
        self.assertIn("pressure_ramp", records[1]["flags_set"])
        self.assertEqual(records[1]["stage"], 2)
        self.assertEqual(records[1]["forecast_bar"], 6.25)
        self.assertEqual(records[1]["preview_bar"], 5.5)
        self.assertEqual(records[1]["shadow_drive_percent"], 54.5)
        for size, error in ((74, 0), (76, -13)):
            legacy = bytearray.fromhex(payloads[1])[:size]
            legacy[2:4] = b"\x04\x00"
            row = decode({"kind": 2, "version": 1, "sequence": 1,
                          "payload_hex": legacy.hex()})["data"]
            self.assertEqual(row["flow_error_percent"], error)
            self.assertIn("ramp_complete", row["flags_set"])
        self.assertEqual(records[2]["elapsed_us"], 1700)

    def test_optional_capture_preserves_production_posterior_updates(self):
        root = Path(__file__).resolve().parents[1]
        native = root / "firmware" / "native_transport"
        source = read_native_source("data_plane.cpp")
        start = source.index("static void flow_debug_capture_decision(")
        end = source.index("\nstatic void flow_debug_capture_command(", start)
        capture_helper = source[start:end]
        start = source.index("static int8_t flow_debug_storage_ready_slot(")
        end = source.index("\nstatic bool storage_optional_work_deferred(", start)
        ready_helper = source[start:end]
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "pump_flow_debug.h"
#include "pump_strength_state.hpp"
static int s_lock;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static coffee_pump_flow_debug_slot_t *s_pump_flow_debug_slots;
static bool s_pump_flow_debug_enabled;
static uint32_t s_pump_flow_debug_dropped_decisions;
static PumpOwner s_pump;
''' + capture_helper + ready_helper + r'''
static coffee_pump_flow_shot_fit_t run(bool capture) {
    coffee_pump_flow_settings_t settings = {};
    coffee_pump_flow_settings_default(&settings);
    settings.drive_exponent = 2.4f;
    settings.pressure_coefficient_per_bar = 0.14f;
    coffee_pump_flow_learning_state_t posterior = {};
    coffee_pump_flow_learning_state_default(&settings, &posterior);
    coffee_pump_flow_debug_slot_t slot = {};
    char shot_id[COFFEE_SHOT_ID_BYTES] = "equivalence-shot";
    slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE;
    slot.next_sequence = 1;
    memcpy(slot.start_snapshot.shot_id, shot_id, sizeof(shot_id));
    s_pump_flow_debug_slots = capture ? &slot : nullptr;
    s_pump_flow_debug_enabled = capture;
    coffee_pump_flow_learner_t learner = {};
    coffee_pump_flow_learner_reset(&learner, 1, 1, 1, &posterior, &settings);
    uint32_t sequence = 0;
    for (uint64_t at = 1000000; at <= 30000000; at += 100000) {
        coffee_pump_flow_learner_record_prediction(&learner, 5.0f, 3000,
            at, ++sequence, 1, 1, 1, true, true, false);
        coffee_pump_flow_learner_update(&learner, &settings, 1.3f, at,
            1000000, 10693, 10.0f, 1, 1, 1, sequence, true, false);
    }
    assert(learner.shot_fit.observations > 0);
    assert(learner.candidate.mean_drive_exponent == settings.drive_exponent);
    for (uint32_t index = 0; index < 32; ++index) {
        coffee_pump_flow_debug_decision_t decision = {};
        decision.decision_us = 1000000ULL + index * 200000ULL;
        decision.desired_percent = static_cast<uint8_t>(40 + index % 10);
        // Accepted observations arrive between records; repeated counts must not
        // report another update. A jump of several observations remains visible.
        decision.independent_observations = index < 2 ? 0 : (index < 4 ? 3 : 5);
        flow_debug_capture_decision(0, &decision, shot_id);
    }
    if (capture) {
        assert(slot.decision_count == 32 && slot.next_sequence == 33);
        assert(!(slot.decisions[1].flags & COFFEE_PUMP_FLOW_DEBUG_LEARNER_UPDATED));
        assert(slot.decisions[2].flags & COFFEE_PUMP_FLOW_DEBUG_LEARNER_UPDATED);
        assert(!(slot.decisions[3].flags & COFFEE_PUMP_FLOW_DEBUG_LEARNER_UPDATED));
        assert(slot.decisions[4].flags & COFFEE_PUMP_FLOW_DEBUG_LEARNER_UPDATED);
        for (unsigned index = 32; index <= COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT; ++index) {
            coffee_pump_flow_debug_decision_t decision = {};
            flow_debug_capture_decision(0, &decision, shot_id);
        }
        assert(slot.decision_count == COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT);
        assert(slot.dropped_decisions == 1);
    } else assert(slot.decision_count == 0);
    return learner.shot_fit;
}
int main() {
    const coffee_pump_flow_shot_fit_t without_capture = run(false);
    const coffee_pump_flow_shot_fit_t with_capture = run(true);
    assert(memcmp(&without_capture, &with_capture, sizeof(with_capture)) == 0);
    static coffee_pump_flow_debug_slot_t slots[COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT] = {};
    slots[0].state = COFFEE_PUMP_FLOW_DEBUG_SLOT_READY;
    coffee_pump_strength_init(&s_pump.state);
    assert(coffee_pump_strength_begin_shot(&s_pump.state,
                                         "capture", "recipe", 1, 80));
    assert(flow_debug_storage_ready_slot(slots) == -1);
    assert(coffee_pump_strength_end_shot(&s_pump.state, "capture"));
    assert(flow_debug_storage_ready_slot(slots) == 0);
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-flow-equality-") as work:
            source_file = Path(work) / "flow-equality.cpp"
            binary = Path(work) / "flow-equality"
            source_file.write_text(harness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra",
                "-Werror", "-I", str(native), str(source_file), *rust_link_args(), "-o", str(binary)],
                capture_output=True, text=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                text=True, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_fetch_pages_in_sequence_and_validate_shot_and_eof(self):
        values = list(SNAPSHOT.unpack(bytes(SNAPSHOT.size)))
        values[0] = 1
        payload_hex = SNAPSHOT.pack(*values).hex()
        pages = [
            {"shot_id": "shot-a", "offset": 0, "next_offset": 1,
             "eof": False, "records": [
                 {"sequence": 0, "at_us": 10, "kind": 1, "version": 1,
                  "payload_hex": payload_hex}]},
            {"shot_id": "shot-a", "offset": 1, "next_offset": 2,
             "eof": True, "records": [
                 {"sequence": 1, "at_us": 20, "kind": 4, "version": 1,
                  "payload_hex": payload_hex}]},
        ]
        urls = []

        class Response:
            def __init__(self, page):
                self.body = json.dumps({"value": page}).encode()
            def __enter__(self): return self
            def __exit__(self, *_): return False
            def read(self): return self.body

        def open_url(url, timeout):
            self.assertEqual(timeout, 15)
            urls.append(url)
            return Response(pages[len(urls) - 1])

        output = io.StringIO()
        with patch("tools.fetch_flow_debug.urllib.request.urlopen", open_url):
            self.assertEqual(fetch("http://controller", "shot-a", output), 2)
        self.assertTrue(urls[0].endswith("?offset=0&limit=4"))
        self.assertTrue(urls[1].endswith("?offset=1&limit=4"))
        rows = [json.loads(line) for line in output.getvalue().splitlines()]
        self.assertEqual([row["sequence"] for row in rows], [0, 1])
        self.assertEqual([row["payload_length"] for row in rows], [293, 293])
        self.assertEqual(rows[-1]["kind_name"], "end_snapshot")

    def test_fetch_rejects_identity_sequence_and_version_mismatch(self):
        class Response:
            def __init__(self, page): self.body = json.dumps(page).encode()
            def __enter__(self): return self
            def __exit__(self, *_): return False
            def read(self): return self.body

        for page in (
                {"shot_id": "other", "offset": 0, "next_offset": 0,
                 "eof": True, "records": []},
                {"shot_id": "shot-a", "offset": 0, "next_offset": 1,
                 "eof": True, "records": [{"sequence": 1, "version": 1,
                 "payload_hex": "01"}]},
                {"shot_id": "shot-a", "offset": 0, "next_offset": 1,
                 "eof": True, "records": [{"sequence": 0, "version": 2,
                 "payload_hex": "01"}]},
        ):
            with self.subTest(page=page), patch(
                    "tools.fetch_flow_debug.urllib.request.urlopen",
                    lambda *_args, **_kwargs: Response(page)):
                with self.assertRaises(ValueError):
                    fetch("http://controller", "shot-a", io.StringIO())


if __name__ == "__main__":
    unittest.main()
