"""Focused checks for Coffee BLE owners and memory-sensitive native seams."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source
from types import SimpleNamespace

from firmware import display_dimensions
from firmware.task_view import TaskView
from tools.browser_source import assemble_browser_app


ROOT = Path(__file__).resolve().parents[1]
NATIVE = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
COFFEE_UART = read_native_source((ROOT / "firmware/native_transport/coffee_uart.c"))
DATA_PLANE = read_native_source("data_plane.cpp")
CORE_CMAKE = (ROOT / "firmware/native_transport/micropython.cmake").read_text()
MAIN = (ROOT / "firmware/main.py").read_text()


def function_body(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    index = opening + 1
    while depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    return source[opening + 1:index - 1]


class NativeOwnerSeamTests(unittest.TestCase):
    def test_dimmerlink_owner_shares_standard_port_a_and_retries_active_shots(self):
        start = DATA_PLANE.index("constexpr int kPumpDimmerRxBufferBytes")
        end = DATA_PLANE.index("void telemetry_task", start)
        owner = DATA_PLANE[start:end]
        for token in ("COFFEE_PUMP_STRENGTH_UART_BAUD",
                      "UART_DATA_8_BITS", "UART_PARITY_DISABLE",
                      "UART_STOP_BITS_1",
                      "COFFEE_PUMP_STRENGTH_UART_TX_GPIO",
                      "COFFEE_PUMP_STRENGTH_UART_RX_GPIO",
                      "COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO",
                      "COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO",
                      "pump_strength_boot_probe(io, &link)",
                      "i2c_new_master_bus(&bus_config, &i2c_bus)",
                      "i2c_master_bus_add_device(i2c_bus, &pressure_config",
                      "kPumpUartCommandGapUs",
                      "wait_command_gap()",
                      "coffee_pump_strength_startup_calibration_attempt",
                      "kPumpStartupPrimeOnUs",
                      "coffee_brew_startup_prime_safe",
                      "coffee_uart_startup_prime_claim",
                      "coffee_uart_startup_prime_release",
                      "coffee_pump_strength_startup_retry_wait_required",
                      "pump_strength_deadline_wait_ticks(startup_retry_at_us)"):
            self.assertIn(token, owner)
        self.assertIn("coffee_pump_strength_retry_wait_remaining_us(", owner)
        self.assertIn("if (set_ack_uncertain && recovery_pending && retry_wait_us != 0)",
                      owner)
        self.assertIn("(void)ulTaskNotifyTake(pdTRUE, retry_wait);", owner)
        for token in ("M5.Ex_I2C", "COFFEE_PUMP_DIMMER_UART_SET_I2C",
                      "coffee_pump_link_resolve"):
            self.assertNotIn(token, owner)
        self.assertIn("bool uart_switch_to_i2c()", owner)
        self.assertIn("if (!interface_switch_committed()) return false;", owner)
        self.assertEqual(DATA_PLANE.count("i2c_new_master_bus("), 1)
        self.assertIn("if (uart_installed && !end_uart()) return false;", owner)
        self.assertIn("if ((i2c_ready || i2c_bus != nullptr || i2c_device != nullptr) &&", owner)
        self.assertIn("if (uart_ready) return true;", owner)
        self.assertIn("pump_strength_wait_for_work(io, &pressure", owner)
        self.assertIn("(void)ulTaskNotifyTake(pdTRUE, timeout);", owner)
        self.assertIn("coffee_uart_startup_prime_cancel", DATA_PLANE)
        self.assertIn("coffee_data_plane_pump_strength_startup_notify", COFFEE_UART)
        self.assertIn("MP_QSTR_startup_calibration_get_valid", COFFEE_UART)
        browser = assemble_browser_app(ROOT / "web").decode("utf-8")
        self.assertIn('value.task_view.pump_strength', browser)
        self.assertIn('pumpIndicator.dataset.state = pumpState', browser)
        self.assertIn('id="header-pump"',
                      (ROOT / "web/index.html").read_text())

    @unittest.skipUnless(os.environ.get("COFFEE_DIAG_BUILD_PATH"), "requires a firmware build")
    def test_compiled_board_has_one_ble_owner_and_the_required_peer_roles(self):
        build = Path(os.environ["COFFEE_DIAG_BUILD_PATH"])
        config = set((build / "sdkconfig").read_text().splitlines())
        for option in ("NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y", "NIMBLE_HOST_TASK_STACK_SIZE=6144",
                       "NIMBLE_ROLE_CENTRAL=y", "NIMBLE_ROLE_OBSERVER=y",
                       "NIMBLE_ROLE_PERIPHERAL=y", "NIMBLE_GATT_CLIENT=y",
                       "NIMBLE_GATT_SERVER=y", "NIMBLE_MAX_CONNECTIONS=1", "CTRL_BLE_MAX_ACT=2"):
            self.assertIn("CONFIG_BT_" + option, config)
        self.assertNotIn("CONFIG_BT_NIMBLE_ROLE_BROADCASTER=y", config)
        modules = (build / "genhdr" / "moduledefs.h").read_text()
        self.assertIn("MP_QSTR_coffee_ble)", modules)
        self.assertNotIn("MP_QSTR_bluetooth)", modules)

    def test_capture_history_uses_psram_and_keeps_diagnostic_tasks_internal(self):
        ring_init = function_body(
            COFFEE_UART, "static bool ensure_storage_record_ring(")
        self.assertIn("heap_caps_calloc", ring_init)
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", ring_init)
        self.assertNotIn("MALLOC_CAP_INTERNAL", ring_init)
        self.assertIn("heap_caps_free(candidate)", ring_init)
        self.assertNotIn("heap_caps_free(coffee_uart.storage_records)",
                         COFFEE_UART)

        storage_pop = function_body(COFFEE_UART, "bool coffee_uart_storage_pop(")
        self.assertIn("storage_records != NULL", storage_pop)
        self.assertIn("coffee_capture_ring_pop(storage_records, record)",
                      storage_pop)

        self.assertIn('xTaskCreate(telemetry_task, "coffee_telemetry"',
                      DATA_PLANE)
        self.assertIn('xTaskCreate(display_task, "coffee_display"',
                      DATA_PLANE)
        for stage in ("telemetry_task_enter", "telemetry_worker_ready",
                      "display_task_enter", "display_canvas_ready",
                      "display_canvas_create_failed"):
            self.assertIn('"%s"' % stage, DATA_PLANE)
        display_task = function_body(DATA_PLANE, "void display_task(")
        self.assertIn("vTaskDelete(nullptr)", display_task)

    def test_connect_call_and_connect_event_failures_have_distinct_status_stages(self):
        call = function_body(NATIVE, "static void begin_connect(")
        call_error = call.index("set_runtime_error(COFFEE_SCALE_STAGE_CONNECT_CALL, result)")
        self.assertLess(call.index("begin_reconnect(result)"), call_error)

        event = function_body(NATIVE, "static void process_connection(")
        event_error = event.index(
            "set_runtime_error(COFFEE_SCALE_STAGE_CONNECT_EVENT, event->status)")
        self.assertLess(event.index("begin_reconnect(event->status)"), event_error)

        names = function_body(NATIVE, "static mp_obj_t stage_name(")
        self.assertIn('COFFEE_SCALE_STAGE_CONNECT_CALL: name = "connect_call"', names)
        self.assertIn('COFFEE_SCALE_STAGE_CONNECT_EVENT: name = "connect_event"', names)
        status = function_body(NATIVE, "static mp_obj_t status_object(")
        self.assertIn("MP_QSTR_last_error_stage, stage_name(runtime_stage)", status)

    def test_mtu_setup_precedes_discovery_and_fences_each_connection_generation(self):
        connect = function_body(NATIVE, "static void begin_connect(")
        self.assertIn("coffee_scale_processor_new_generation", connect)
        self.assertIn("pending_connection_generation = generation", connect)
        self.assertIn("(void *)(uintptr_t)generation", connect)

        callback = function_body(NATIVE,
            "static int setup_mtu_callback(uint16_t connection,")
        self.assertIn("EVENT_SETUP_MTU_COMPLETE", callback)
        self.assertIn(".negotiated_mtu = mtu", callback)
        self.assertIn("queue_callback_event(&event, false)", callback)

        connection = function_body(NATIVE, "static void process_connection(")
        self.assertIn("coffee_scale_lifecycle_take_connection_attempt", connection)
        failed_attempt = connection[
            connection.index("if (event->status != 0)"):]
        self.assertIn("connecting_device_set = false", failed_attempt)
        self.assertIn("memset(&connecting_device, 0, sizeof(connecting_device))",
                      failed_attempt)
        self.assertIn("if (!current_attempt) return;", connection)
        self.assertIn("event->connection_generation", connection)
        self.assertIn("COFFEE_SCALE_STAGE_MTU_EXCHANGE", connection)
        self.assertIn("begin_connection_mtu_setup", connection)
        self.assertNotIn("start_service_discovery", NATIVE)

        event = function_body(NATIVE, "static void process_setup_mtu_event(")
        self.assertIn("coffee_scale_gatt_setup_mtu_result", event)
        self.assertIn("COFFEE_SCALE_GATT_SETUP_RESULT_STALE", event)
        self.assertIn("begin_reconnect(gatt.setup_error)", event)
        self.assertIn("EVENT_SETUP_MTU_COMPLETE", function_body(
            NATIVE, "static void process_event("))

        current = function_body(NATIVE,
            "static bool callback_connection_is_current(")
        self.assertIn("event->connection_generation == live.generation", current)
        for signature in (
            "static int service_discovery_callback(",
            "static int characteristic_discovery_callback(",
        ):
            self.assertIn("connection_generation = (uint32_t)(uintptr_t)argument",
                          function_body(NATIVE, signature))
        for signature in (
            "static int gatt_discover_service(void *context, uint16_t handle,",
            "static int gatt_discover_characteristics(void *context, uint16_t handle,",
            "static int gatt_discover_descriptors(void *context, uint16_t handle,",
            "static int gatt_write_cccd(void *context, uint16_t handle,",
        ):
            self.assertIn("(void *)(uintptr_t)connection_generation",
                          function_body(NATIVE, signature))
        disconnect = function_body(NATIVE, "static void process_disconnect(")
        self.assertIn("event->connection_generation == live.generation", disconnect)
        wait = function_body(NATIVE, "static TickType_t next_wait_ticks(")
        self.assertIn("gatt.setup_deadline_us", wait)
        self.assertIn("COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING", wait)
        timers = function_body(NATIVE, "static void process_timers(")
        self.assertIn("coffee_scale_gatt_setup_expire", timers)
        self.assertIn('COFFEE_SCALE_STAGE_MTU_EXCHANGE: name = "mtu_exchange"',
                      function_body(NATIVE, "static mp_obj_t stage_name("))

    def test_diagnostic_callbacks_keep_their_original_request_identity(self):
        capture = function_body(NATIVE,
            "static uint32_t diagnostic_callback_connection_generation(")
        self.assertIn("diagnostic_probe.request_id == request_id", capture)
        self.assertIn("diagnostic_probe.connection == connection", capture)
        self.assertIn("generation = diagnostic_probe.generation", capture)

        descriptor_callback = function_body(NATIVE,
            "static int diagnostic_command_descriptor_callback(")
        self.assertIn("request_id, true", descriptor_callback)
        copied_descriptor = function_body(NATIVE,
            "static int queue_descriptor_discovery_event(")
        self.assertIn("event.request_id = request_id", copied_descriptor)
        for signature in (
            "static int diagnostic_mtu_callback(",
            "static int diagnostic_command_write_callback(",
        ):
            callback = function_body(NATIVE, signature)
            self.assertIn("request_id = (uint32_t)(uintptr_t)argument", callback)
            self.assertIn(".request_id = request_id", callback)
            self.assertIn("diagnostic_callback_connection_generation", callback)

        match = function_body(NATIVE,
            "static bool diagnostic_probe_event_matches(")
        self.assertIn("diagnostic_probe.request_id == event->request_id", match)
        self.assertIn("coffee_scale_diag_probe_matches(&diagnostic_probe,",
                      match)
        self.assertIn("event->request_id, event->conn_handle", match)
        descriptor = function_body(NATIVE,
            "static int gatt_discover_descriptors(void *context, uint16_t handle,")
        self.assertIn("callback_argument = (void *)(uintptr_t)request_id",
                      descriptor)
        write = function_body(NATIVE,
            "static int gatt_write_cccd(void *context, uint16_t handle,")
        self.assertIn("diagnostic_command_write_callback", write)
        self.assertIn("(void *)(uintptr_t)request_id", write)
        mtu = function_body(NATIVE, "static void execute_diagnostic_probe(")
        self.assertIn("diagnostic_mtu_callback", mtu)
        self.assertIn("(void *)(uintptr_t)request->probe_id", mtu)

    def test_peer_completed_mtu_is_captured_before_owner_connect_processing(self):
        gap = function_body(NATIVE,
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        self.assertIn("case BLE_GAP_EVENT_MTU:", gap)
        mtu_case = gap.split("case BLE_GAP_EVENT_MTU:", 1)[1].split(
            "case BLE_GAP_EVENT_DISCONNECT:", 1)[0]
        for evidence in (
            "(uint32_t)(uintptr_t)argument",
            "pending_connection_generation == generation",
            "connection_handle == event->mtu.conn_handle",
            "live.generation == generation",
            "event->mtu.channel_id",
            "event->mtu.value",
            "copy.channel_id = event->mtu.channel_id",
            "copy.kind = EVENT_PEER_MTU_COMPLETE",
            "copy.received_us",
            "BLE_L2CAP_CID_ATT",
            "coffee_scale_gatt_mtu_evidence_record",
            "queue_callback_event(&copy, false)",
        ):
            self.assertIn(evidence, mtu_case)
        for forbidden in ("ble_gap_", "ble_gattc_", "ble_att_"):
            self.assertNotIn(forbidden, mtu_case)
        queue = function_body(NATIVE, "static void queue_callback_event(")
        self.assertIn("wake_manager();", queue)

        connection = function_body(NATIVE, "static void process_connection(")
        attempt = connection.index(
            "coffee_scale_lifecycle_take_connection_attempt")
        live_connect = connection.index("coffee_scale_live_connect(&live")
        handle_bind = connection.index("connection_handle = event->conn_handle")
        first_unlock = connection.index("portEXIT_CRITICAL(&owner_mux)", attempt)
        self.assertLess(attempt, live_connect)
        self.assertLess(live_connect, first_unlock)
        self.assertLess(handle_bind, first_unlock)

        begin = function_body(NATIVE,
            "static int begin_connection_mtu_setup(")
        self.assertIn("peer_mtu_evidence_snapshot", begin)
        self.assertIn("coffee_scale_gatt_setup_begin_peer_mtu", begin)
        self.assertIn("coffee_scale_gatt_setup_begin_wait_peer_mtu", begin)

        peer_event = function_body(NATIVE,
            "static void process_peer_mtu_event(")
        self.assertIn("callback_connection_is_current", peer_event)
        self.assertIn("evidence.mtu != event->negotiated_mtu", peer_event)
        self.assertIn("coffee_scale_gatt_setup_peer_mtu_result", peer_event)
        process = function_body(NATIVE, "static void process_event(")
        self.assertIn("case EVENT_PEER_MTU_COMPLETE:", process)
        self.assertIn("process_peer_mtu_event(event)", process)

    def test_link_diagnostics_preserve_gap_request_acceptance(self):
        gap = function_body(NATIVE,
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        cases = (
            "case BLE_GAP_EVENT_CONN_UPDATE_REQ:",
            "case BLE_GAP_EVENT_L2CAP_UPDATE_REQ:",
            "case BLE_GAP_EVENT_CONN_UPDATE:",
            "case BLE_GAP_EVENT_ENC_CHANGE:",
        )
        for case in cases:
            start = gap.index(case)
            next_case = gap.find("\n        case ", start + len(case))
            end = len(gap) if next_case < 0 else next_case
            self.assertNotIn("return", gap[start:end])
        self.assertTrue(gap.rstrip().endswith("return 0;"))
        self.assertIn("link_diag_record_update_request", gap)
        actual = function_body(NATIVE,
            "static bool link_diag_actual_connection(")
        self.assertIn("ble_gap_conn_find(handle, &desc)", actual)

    def test_native_module_is_staged_and_links_the_existing_idf_bt_owner(self):
        for source in ("coffee_ble.c", "bookoo_scale.c",
                       "bookoo_scale_gatt.c", "bookoo_scale_lifecycle.c"):
            self.assertIn(source, CORE_CMAKE)
        self.assertIn("idf_component_get_property(COFFEE_BT_COMPONENT_LIB bt COMPONENT_LIB)",
                      CORE_CMAKE)
        self.assertIn("target_link_libraries(usermod_coffee_ble INTERFACE ${COFFEE_BT_COMPONENT_LIB})",
                      CORE_CMAKE)
        self.assertIn("MP_REGISTER_MODULE(MP_QSTR_coffee_ble, coffee_ble_module)",
                      NATIVE)


    def test_discovery_completes_before_exact_address_connect(self):
        body = function_body(NATIVE, "static void process_scan_complete(")
        self.assertLess(body.index("scan_active = false;"),
                        body.index("find_remembered_candidate"))
        self.assertLess(body.index("find_remembered_candidate"),
                        body.index("begin_connect"))
        self.assertIn("find_remembered_candidate", body)
        self.assertIn("COFFEE_SCALE_CONNECTING", body)
        self.assertIn("BLE_GAP_EVENT_DISC_COMPLETE", NATIVE)
        self.assertIn("BLE_GAP_EVENT_DISC", NATIVE)
        self.assertIn("ble_gattc_disc_svc_by_uuid", NATIVE)
        self.assertIn("ble_gattc_disc_all_chrs", NATIVE)
        self.assertIn("ble_gattc_disc_all_dscs", NATIVE)
        self.assertIn("BOOKOO_CCCD_UUID", NATIVE)
        self.assertIn("coffee_scale_gatt_descriptor_event", NATIVE)
        self.assertIn("COFFEE_SCALE_RECONNECTING", NATIVE)
        self.assertIn("coffee_scale_tare_request_allowed", NATIVE)
        self.assertIn("coffee_scale_tare_verify_candidate", NATIVE)
        self.assertIn("coffee_scale_tare_disposition_unknown_on_disconnect", NATIVE)
        self.assertIn("BOOKOO_PLAIN_TARE[] = {0x03, 0x0A, 0x01, 0x00, 0x00, 0x08}",
                      NATIVE)

    def test_clean_build_entrypoint_reports_precondition_failure_without_child_work(self):
        with tempfile.TemporaryDirectory(prefix="coffee-build-precondition-") as temp:
            existing_workspace = Path(temp) / "already-exists"
            existing_workspace.mkdir()
            log_path = Path(temp) / "build.log"
            with log_path.open("w") as log:
                result = subprocess.run([
                    "/bin/bash", str(ROOT / "tools/build-firmware.sh"),
                    str(existing_workspace)], stdout=log,
                    stderr=subprocess.STDOUT, check=False,
                    env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"))
            self.assertEqual(result.returncode, 2)
            self.assertIn("Usage:", log_path.read_text(encoding="utf-8"))

    def test_pipeline_decoder_runs_after_handoff_lock_is_released(self):
        body = function_body(NATIVE, "static void process_timers(")
        lock_release = body.index("portEXIT_CRITICAL(&pipeline_mux)")
        decoder = body.index("coffee_scale_processor_process_one(")
        self.assertLess(lock_release, decoder)
        self.assertNotIn("portENTER_CRITICAL(&pipeline_mux)",
                         body[lock_release + 1:decoder])

    def test_scale_handoff_loss_retains_callback_receive_range(self):
        body = function_body(NATIVE, "static void process_timers(")
        self.assertIn("&handoff_loss_first_us", body)
        self.assertIn("&handoff_loss_last_us", body)
        loss_start = body.index("if (lost_frames != last_handoff_lost_frames)")
        loss_end = body.index("uint32_t callback_drops", loss_start)
        handoff = body[loss_start:loss_end]
        self.assertIn("submit_scale_loss", handoff)
        self.assertIn("handoff_loss_first_us", handoff)
        self.assertIn("handoff_loss_last_us", handoff)
        self.assertNotIn("submit_scale_quality(COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS",
                         handoff)

    def test_tare_submission_is_recorded_before_plain_write(self):
        body = function_body(NATIVE, "static void execute_request(")
        submission = body.index(
            "submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED")
        write = body.index("ble_gattc_write_flat(connection, handle,")
        self.assertLess(submission, write)
        self.assertIn("request->tare_id", body[submission:write])

    def test_brew_timer_phase_reaches_connection_bound_ble_write_owner(self):
        publisher = function_body(DATA_PLANE,
            "void publish_shot_live_status(")
        phase = publisher.index("coffee_bookoo_timer_phase_observe(")
        handoff = publisher.index("coffee_ble_brew_timer_event(&timer_event)")
        self.assertLess(phase, handoff)
        self.assertLess(publisher.rfind("portEXIT_CRITICAL(&s_lock)"), phase)
        self.assertIn("shot_live.preinfusion.normal_brew_start_us", publisher)
        self.assertIn("shot_live.machine_end_us", publisher)
        self.assertIn("cleaning_brew_rise_us", publisher)
        telemetry = function_body(DATA_PLANE, "void telemetry_task(void *context) {")
        self.assertIn("xQueueReceive(s_telemetry_queue, &input", telemetry)
        self.assertIn("pdMS_TO_TICKS(100)", telemetry)
        self.assertIn("qualification_deadline_us", telemetry)
        self.assertIn("qualification_wait_ticks", telemetry)
        self.assertIn("input_queue_drained", telemetry)
        self.assertIn("telemetry_cleaning_qualification_advance(&telemetry",
                      telemetry)
        self.assertIn("uxQueueMessagesWaiting(s_telemetry_queue) == 0",
                      telemetry)
        cleaning_expiry = function_body(DATA_PLANE,
            "void telemetry_expire_cleaning_edges(")
        self.assertIn("kCleaningChordWindowUs", cleaning_expiry)
        cleaning = function_body(DATA_PLANE,
            "bool telemetry_observe_cleaning_edges(TelemetryState *state, bool brew_rise,\n        bool hot_water_rise, bool brew_starts_machine_cycle, uint64_t at) {")
        self.assertIn("telemetry_expire_cleaning_edges(state, at)", cleaning)

        enqueue = function_body(NATIVE, "bool coffee_ble_brew_timer_event(")
        self.assertIn("coffee_bookoo_timer_event_queue_push", enqueue)
        self.assertIn("xTaskNotifyGive(task)", enqueue)
        self.assertIn("COFFEE_BOOKOO_TIMER_REASON_OWNER_NOT_READY", enqueue)

        advance = function_body(NATIVE, "static void advance_brew_timer(")
        self.assertIn("coffee_bookoo_timer_link_matches", advance)
        self.assertIn("coffee_bookoo_timer_command_payload", advance)
        self.assertIn("ble_gattc_write_flat", advance)
        self.assertIn("COFFEE_BLE_MTU_SETUP_TIMEOUT_US", advance)
        self.assertIn("tare_state == TARE_QUEUED", advance)
        self.assertIn("tare_state == TARE_SUBMITTED", advance)
        self.assertIn("tare_diagnostic_busy_locked()", advance)

        callback = function_body(NATIVE, "static void process_write_event(")
        self.assertIn("WRITE_BREW_TIMER", callback)
        self.assertIn("coffee_bookoo_timer_complete", callback)
        manager = function_body(NATIVE, "static void manager_task(void *argument) {")
        self.assertIn("process_brew_timer_events()", manager)
        self.assertIn("advance_brew_timer()", manager)
        self.assertIn("request_conflicts_with_brew_timer_write", manager)
        timeout = function_body(NATIVE, "static void process_timers(void) {")
        self.assertIn("coffee_bookoo_timer_expire", timeout)
        self.assertIn("begin_reconnect(ESP_ERR_TIMEOUT)", timeout)

    def test_telemetry_worker_advances_scale_only_after_shared_queue_drain(self):
        progress = function_body(DATA_PLANE,
            "void telemetry_advance_scale_watermark_if_drained(")
        self.assertIn("uxQueueMessagesWaiting(s_telemetry_queue) != 0", progress)
        self.assertIn("advance_scale_watermark(now_us())", progress)
        worker = function_body(DATA_PLANE, "void telemetry_task(void *context) {")
        drop_apply = worker.index("telemetry_apply_scale_drops(&telemetry)")
        progress_call = worker.index(
            "telemetry_advance_scale_watermark_if_drained(&telemetry)")
        self.assertLess(drop_apply, progress_call)


    def test_disconnect_fence_precedes_event_queue_and_blocks_publish(self):
        callback = function_body(NATIVE,
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        disconnect_start = callback.index("case BLE_GAP_EVENT_DISCONNECT:")
        disconnect_end = callback.index("case BLE_GAP_EVENT_NOTIFY_RX:", disconnect_start)
        disconnect = callback[disconnect_start:disconnect_end]
        self.assertLess(disconnect.index("disconnect_pending = true"),
                        disconnect.index("queue_callback_event"))
        self.assertIn("coffee_scale_live_invalidate", disconnect)
        timers = function_body(NATIVE, "static void process_timers(")
        publisher = function_body(NATIVE,
            "static void coffee_ble_publish_scale_snapshot_for_owner(")
        self.assertIn("coffee_ble_publish_scale_snapshot_for_owner(&processed, &snapshot)",
                      timers)
        self.assertIn("lifecycle.state == COFFEE_SCALE_READY &&\n"
                      "        !disconnect_pending", publisher)

    def test_saved_selection_enters_indefinite_reconnect_at_host_sync(self):
        body = function_body(NATIVE, "static void process_event(")
        sync = body[body.index("case EVENT_SYNC:"):body.index("case EVENT_HOST_RESET:")]
        self.assertIn("remembered_device_set", sync)
        self.assertIn("COFFEE_SCALE_RECONNECTING", sync)
        self.assertIn("begin_scan(!selected)", sync)
        scan = function_body(NATIVE, "static mp_obj_t coffee_ble_scan(")
        self.assertIn("state == COFFEE_SCALE_RECONNECTING", scan)

    def test_startup_deadline_fences_each_slow_host_stage(self):
        manager = function_body(NATIVE, "static void manager_task(void *argument) {")
        init_call = manager.index("start_ops.nimble_init")
        init_fence = manager.index("expire_startup_at_deadline", init_call)
        init_result = manager.index("coffee_scale_lifecycle_nimble_init_result", init_fence)
        host_gate = manager.index("may_start_host", init_result)
        host_call = manager.index("start_ops.host_task_start", host_gate)
        host_fence = manager.index("expire_startup_at_deadline", host_call)
        host_result = manager.index("coffee_scale_lifecycle_host_task_result", host_fence)
        self.assertLess(init_call, init_fence)
        self.assertLess(init_fence, init_result)
        self.assertLess(host_gate, host_call)
        self.assertLess(host_call, host_fence)
        self.assertLess(host_fence, host_result)

    def test_connect_gatt_and_disconnect_failures_share_capped_retry(self):
        retry = function_body(NATIVE,
            "static void schedule_reconnect_retry_locked(uint64_t now_us) {")
        self.assertIn("coffee_scale_lifecycle_schedule_reconnect_retry_us", retry)
        reconnect = function_body(NATIVE,
            "static void begin_reconnect_with_policy(int error, bool schedule_retry) {")
        self.assertIn("if (live.connected || disconnect_pending)", reconnect)
        self.assertIn("schedule_reconnect_retry_locked(now_us)", reconnect)
        self.assertIn("if (schedule_retry)", reconnect)
        self.assertIn("begin_reconnect(event->status)",
                      function_body(NATIVE, "static void process_connection("))
        for signature in (
            "static void process_service_event(",
            "static void process_characteristic_event(",
            "static void process_descriptor_event(",
            "static void process_write_event(",
        ):
            self.assertIn("begin_reconnect(", function_body(NATIVE, signature))
        disconnect = function_body(NATIVE, "static void process_disconnect(")
        self.assertIn("!select_pending && !manual_scan", disconnect)

    def test_manual_scan_during_reconnect_waits_for_link_then_stays_selectable(self):
        request = function_body(NATIVE, "static void execute_request(")
        scan_request = request[request.index("if (request->kind == REQUEST_SCAN)"):
                               request.index("if (request->kind == REQUEST_SELECT)")]
        self.assertIn("bool link_pending = live.connected || disconnect_pending ||", scan_request)
        self.assertIn("pending_manual_scan = true", scan_request)
        self.assertIn("termination_pending", scan_request)
        active_link = scan_request[
            scan_request.index("if ((state == COFFEE_SCALE_READY"):
            scan_request.index("if (state == COFFEE_SCALE_SELECTABLE &&")]
        self.assertNotIn("begin_scan", active_link)
        reconnect_wait = scan_request[scan_request.index("else if (state == COFFEE_SCALE_RECONNECTING)"):]
        self.assertLess(reconnect_wait.index("COFFEE_SCALE_SCANNING"),
                        reconnect_wait.index("begin_scan(true)"))
        disconnect = function_body(NATIVE, "static void process_disconnect(")
        self.assertLess(disconnect.index("else if (manual_scan)"),
                        disconnect.index("begin_scan(true)"))
        manual_disconnect = disconnect[disconnect.index("else if (manual_scan)"):]
        self.assertLess(manual_disconnect.index("COFFEE_SCALE_SCANNING"),
                        manual_disconnect.index("begin_scan(true)"))
        completion = function_body(NATIVE, "static void process_scan_complete(")
        self.assertIn("COFFEE_SCALE_SELECTABLE", completion)
        self.assertIn("scan_active = false", completion)
        self.assertNotIn("candidate_count = 0", completion)
        self.assertIn("coffee_scale_lifecycle_schedule_reconnect_retry_us", NATIVE)


if __name__ == "__main__":
    unittest.main()
