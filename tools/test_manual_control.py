"""Focused direct-control service tests over compiled native service requests."""
import unittest
from unittest.mock import patch

from firmware import coffee_control
from firmware.native_transport import NativeTransport
from tools.native_protocol import NATIVE_PROTOCOL


class FakeNativeDriver:
    def __init__(self):
        self.service_calls = []
        self.control_renew_calls = []
        self.control_status_calls = 0
        self.claims = {}
        self.programs = []
        self.reject_next = None
        self.raise_next = None

    def protocol_validate_frame(self, frame_name, frame):
        return NATIVE_PROTOCOL.protocol_validate_frame(frame_name, frame)

    def protocol_decode_frame(self, frame_name, frame):
        return NATIVE_PROTOCOL.protocol_decode_frame(frame_name, frame)

    def protocol_decode_signal(self, signal_name, frame):
        return NATIVE_PROTOCOL.protocol_decode_signal(signal_name, frame)

    def protocol_encode_signal(self, signal_name, value):
        return NATIVE_PROTOCOL.protocol_encode_signal(signal_name, value)

    def protocol_repair_frame(self, frame_name, frame):
        return NATIVE_PROTOCOL.protocol_repair_frame(frame_name, frame)

    def protocol_make_frame(self, frame_name, payload):
        return NATIVE_PROTOCOL.protocol_make_frame(frame_name, payload)

    def control_open(self, session_id, runtime_id, profile_revision, lease_ms,
                     service_session=None):
        return {"state": "opened", "generation": 0, "run_generation": 1}

    def control_renew(self, session_id, request_id, lease_ms):
        self.control_renew_calls.append((session_id, request_id, lease_ms))
        return {"state": "accepted", "request_id": request_id}

    def control_status(self, session_id):
        self.control_status_calls += 1
        return {"active": True, "expired": False, "now_us": 1,
                "lease_expires_us": 100000000}

    def control_close(self, session_id, request_id):
        return {"state": "closed", "request_id": request_id}

    @staticmethod
    def _claim_groups(payload):
        offset = 13  # CSG1, operation, owner id, lease
        groups = []
        for direction in ("lcc_to_gicar", "gicar_to_lcc"):
            present = payload[offset]
            offset += 1
            if not present:
                continue
            descriptor_start = offset
            length = payload[offset]
            descriptor_end = offset + 10 + length
            descriptor = payload[descriptor_start:descriptor_end]
            offset = descriptor_end
            masks = payload[offset:offset + length]
            offset += length
            groups.append((direction, descriptor, masks))
        return groups

    def control_service(self, session_id, request_id, payload):
        operation = payload[4]
        owner_id = int.from_bytes(payload[5:9], "little")
        self.service_calls.append((operation, owner_id, bytes(payload)))
        if self.raise_next == operation:
            self.raise_next = None
            raise OSError("injected lost native receipt")
        if self.reject_next is not None and self.reject_next[0] == operation:
            _, result_code = self.reject_next
            self.reject_next = None
            return {"state": "rejected", "control_result": result_code}
        if operation == 1:
            groups = self._claim_groups(payload)
            for other_id, other_groups in self.claims.items():
                for direction, descriptor, masks in groups:
                    for other_direction, other_descriptor, other_masks in other_groups:
                        if direction != other_direction:
                            continue
                        if descriptor != other_descriptor:
                            return {"state": "rejected", "control_result": 7}
                        if any(left & right for left, right in zip(masks, other_masks)):
                            return {"state": "rejected", "control_result": 8}
            self.claims[owner_id] = groups
        elif operation == 2:
            self.programs.append(bytes(payload))
        elif operation == 5:
            self.claims.pop(owner_id, None)
        return {"state": "accepted", "request_id": request_id}


class ManualControlServiceTests(unittest.TestCase):
    def setUp(self):
        self.now = [1000]
        self.clock = patch("firmware.coffee_control_runtime._ticks_ms",
                           side_effect=lambda: self.now[0])
        self.clock.start()
        self.driver = FakeNativeDriver()
        self.transport = NativeTransport({}, "profile-test", "runtime-test",
                                         native_driver=self.driver)
        self.control = coffee_control.ControlService(self.transport)

    def tearDown(self):
        self.clock.stop()

    def command(self, client, request, action, runtime="runtime-test"):
        return self.control.manual_command(runtime, client, request, action)

    def test_read_without_owner_is_pure_and_reports_all_supported_fields(self):
        snapshot = self.control.manual_snapshot()
        self.assertTrue(snapshot["available"])
        self.assertEqual(snapshot["runtime_id"], "runtime-test")
        self.assertEqual(snapshot["profile_revision"], "profile-test")
        self.assertEqual(snapshot["heat"]["mode"], "auto")
        self.assertEqual(len(snapshot["signals"]), 9)
        self.assertTrue(all(item["mode"] == "auto"
                            for item in snapshot["signals"].values()))
        self.assertEqual(self.driver.service_calls, [])
        self.assertEqual(self.driver.control_renew_calls, [])
        self.assertEqual(self.driver.control_status_calls, 0)

    def test_snapshot_observes_lease_expiry_without_renewing_or_releasing(self):
        self.command("browser-a", "set-1", {"action": "set",
                     "signal": "brew_path_valve", "value": "on"})
        claim_payload = next(payload for operation, _, payload in
                             self.driver.service_calls if operation == 1)
        self.assertEqual(int.from_bytes(claim_payload[9:13], "little"), 10000)
        service_calls = len(self.driver.service_calls)
        renew_calls = len(self.driver.control_renew_calls)
        self.now[0] += coffee_control.MANUAL_CONTROL_LEASE_MS
        snapshot = self.control.manual_snapshot()
        self.assertEqual(snapshot["signals"]["brew_path_valve"]["mode"], "auto")
        self.assertEqual(len(self.driver.service_calls), service_calls)
        self.assertEqual(len(self.driver.control_renew_calls), renew_calls)

    def test_renew_refreshes_nonheat_claims_and_leaves_heat_deadline_untouched(self):
        self.command("browser-a", "set-valve", {"action": "set",
                     "signal": "brew_path_valve", "value": "on"})
        self.command("browser-a", "set-heat", {"action": "set",
                     "signal": "heater_request", "value": 45})
        state = self.control.manual_control._manual_clients["browser-a"]
        valve_id = state["claims"]["brew_path_valve"].owner_id
        heat_id = state["claims"]["heat"].owner_id
        heat_deadline = state["claims"]["heat"]._lease_deadline_ms
        self.now[0] += 3000
        before = len(self.driver.service_calls)
        self.command("browser-a", "renew-1", {"action": "renew"})
        renewed = [owner for operation, owner, _ in self.driver.service_calls[before:]
                   if operation == 4]
        self.assertEqual(renewed, [valve_id])
        self.assertNotEqual(valve_id, heat_id)
        self.assertEqual(state["claims"]["heat"]._lease_deadline_ms, heat_deadline)
        self.assertEqual(self.control.manual_snapshot()["heat"]["mode"], "manual")

    def test_explicit_heat_apply_restarts_ten_second_lease_but_replay_does_not(self):
        self.command("browser-a", "apply-35", {"action": "set",
                     "signal": "heater_request", "value": 35})
        state = self.control.manual_control._manual_clients["browser-a"]
        claim = state["claims"]["heat"]
        first_deadline = claim._lease_deadline_ms
        self.now[0] = first_deadline - 2000

        self.command("browser-a", "apply-50", {"action": "set",
                     "signal": "heater_request", "value": 50})
        second_deadline = claim._lease_deadline_ms
        self.assertEqual(second_deadline, self.now[0] + 10000)
        self.assertGreater(second_deadline, first_deadline)

        calls = len(self.driver.service_calls)
        duplicate = self.command("browser-a", "apply-50", {"action": "set",
                            "signal": "heater_request", "value": 50})
        self.assertTrue(duplicate["duplicate"])
        self.assertEqual(len(self.driver.service_calls), calls)
        self.assertEqual(claim._lease_deadline_ms, second_deadline)

        self.now[0] += 2000
        snapshot = self.control.manual_snapshot()
        self.assertEqual(snapshot["heat"]["mode"], "manual")
        self.assertEqual(snapshot["heat"]["percent"], 50)
        self.assertEqual(snapshot["heat"]["remaining_ms"], 8000)
        self.now[0] = second_deadline
        self.assertEqual(self.control.manual_snapshot()["heat"]["mode"], "auto")

    def test_rejected_heat_program_keeps_prior_value_and_deadline(self):
        self.command("browser-a", "apply-35", {"action": "set",
                     "signal": "heater_request", "value": 35})
        state = self.control.manual_control._manual_clients["browser-a"]
        claim = state["claims"]["heat"]
        deadline = claim._lease_deadline_ms
        self.now[0] += 8000
        self.driver.reject_next = (2, 2)
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-a", "apply-rejected", {"action": "set",
                         "signal": "heater_request", "value": 50})
        self.assertEqual(raised.exception.code, "service_busy")
        self.assertEqual(claim._lease_deadline_ms, deadline)
        snapshot = self.control.manual_snapshot()
        self.assertEqual(snapshot["heat"]["percent"], 35)
        self.assertEqual(snapshot["heat"]["remaining_ms"], 2000)
        self.assertEqual(snapshot["requests"][0]["state"], "failed")

    def test_heat_renewal_failure_keeps_known_or_uncertain_effect_visible(self):
        self.command("browser-a", "apply-35", {"action": "set",
                     "signal": "heater_request", "value": 35})
        state = self.control.manual_control._manual_clients["browser-a"]
        claim = state["claims"]["heat"]
        deadline = claim._lease_deadline_ms
        self.now[0] += 8000
        self.driver.reject_next = (4, 2)
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-a", "apply-50-rejected-renew", {
                "action": "set", "signal": "heater_request", "value": 50})
        self.assertEqual(raised.exception.code, "service_busy")
        snapshot = self.control.manual_snapshot()
        self.assertEqual(snapshot["heat"]["percent"], 50)
        self.assertEqual(snapshot["heat"]["remaining_ms"], 2000)
        self.assertNotIn("uncertain", snapshot["heat"])
        self.assertEqual(snapshot["requests"][0]["state"], "failed")
        self.assertEqual(claim._lease_deadline_ms, deadline)

        self.driver.raise_next = 4
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-a", "apply-25-unknown-renew", {
                "action": "set", "signal": "heater_request", "value": 25})
        self.assertEqual(raised.exception.code, "service_request_failed")
        snapshot = self.control.manual_snapshot()
        self.assertEqual(snapshot["heat"]["percent"], 25)
        self.assertTrue(snapshot["heat"]["uncertain"])
        self.assertEqual(snapshot["requests"][0]["state"], "unknown")

    def test_stale_runtime_and_another_client_conflict_do_not_change_claims(self):
        with self.assertRaisesRegex(coffee_control.ControlError, "another runtime"):
            self.command("browser-a", "stale", {"action": "set",
                         "signal": "brew_path_pump", "value": "on"},
                         runtime="old-runtime")
        self.command("browser-a", "pump", {"action": "set",
                     "signal": "brew_path_pump", "value": "on"})
        count = len(self.driver.service_calls)
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-b", "pump", {"action": "set",
                         "signal": "brew_path_pump", "value": "off"})
        self.assertEqual(raised.exception.code, "manual_signal_conflict")
        self.assertEqual(len(self.driver.service_calls), count)

    def test_lost_response_duplicate_reconciles_without_replaying_program(self):
        first = self.command("browser-a", "same-id", {"action": "set",
                           "signal": "top_brew_led", "value": "on"})
        count = len(self.driver.service_calls)
        second = self.command("browser-a", "same-id", {"action": "set",
                            "signal": "top_brew_led", "value": "on"})
        self.assertTrue(second["duplicate"])
        self.assertEqual(second["request_id"], first["request_id"])
        self.assertEqual(len(self.driver.service_calls), count)
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-a", "same-id", {"action": "set",
                         "signal": "top_brew_led", "value": "off"})
        self.assertEqual(raised.exception.code, "request_id_conflict")
        self.assertEqual(len(self.driver.service_calls), count)
        self.assertEqual(second["requests"][0]["state"], "accepted")

    def test_unknown_native_result_is_reconciled_without_retry(self):
        self.driver.raise_next = 2
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-a", "uncertain", {"action": "set",
                         "signal": "steam_button", "value": "on"})
        self.assertEqual(raised.exception.code, "service_request_failed")
        snapshot = self.control.manual_snapshot()
        self.assertEqual(snapshot["requests"][0]["state"], "unknown")
        count = len(self.driver.service_calls)
        result = self.command("browser-a", "uncertain", {"action": "set",
                             "signal": "steam_button", "value": "on"})
        self.assertTrue(result["duplicate"])
        self.assertEqual(result["result"]["state"], "unknown")
        self.assertEqual(len(self.driver.service_calls), count)

    def test_unavailable_native_binding_is_readable_but_not_mutated(self):
        unavailable = coffee_control.ControlService(NativeTransport(
            {}, "profile-test", "runtime-test", native_driver=None))
        snapshot = unavailable.manual_snapshot()
        self.assertFalse(snapshot["available"])
        self.assertIn("native data-plane support", snapshot["reason"])

    def test_invalid_heat_percent_never_reaches_native_owner(self):
        for value in (True, 12, 101, 50.0):
            with self.subTest(value=value):
                before = len(self.driver.service_calls)
                with self.assertRaises(coffee_control.ControlError):
                    self.command("browser-a", "bad-%s" % repr(value), {
                        "action": "set", "signal": "heater_request",
                        "value": value})
                self.assertEqual(len(self.driver.service_calls), before)

    def test_light_group_replacement_failure_does_not_report_old_or_new_values(self):
        self.command("browser-a", "top", {"action": "set",
                     "signal": "top_brew_led", "value": "on"})
        self.driver.reject_next = (2, 2)
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-a", "add-middle", {"action": "set",
                         "signal": "middle_steam_led", "value": "on"})
        self.assertEqual(raised.exception.code, "service_busy")
        snapshot = self.control.manual_snapshot()
        for name in ("top_brew_led", "middle_steam_led"):
            self.assertEqual(snapshot["signals"][name]["mode"], "auto")
        self.assertFalse(self.driver.claims)

    def test_light_fields_share_one_nonoverlapping_native_mask(self):
        self.command("browser-a", "top", {"action": "set",
                     "signal": "top_brew_led", "value": "on"})
        self.command("browser-a", "middle", {"action": "set",
                     "signal": "middle_steam_led", "value": "on"})
        self.assertEqual(len(self.driver.claims), 1)
        groups = next(iter(self.driver.claims.values()))
        self.assertEqual(len(groups), 1)
        self.assertEqual(groups[0][2][2], 0x05)
        snapshot = self.control.manual_snapshot()
        self.assertEqual(snapshot["signals"]["top_brew_led"]["mode"], "on")
        self.assertEqual(snapshot["signals"]["middle_steam_led"]["mode"], "on")

    def test_native_mask_rejects_overlap_with_an_ordinary_library_owner(self):
        library_claim = self.control.claim("library-pid", ("brew_path_pump",),
                                           lease_ms=10000)
        before = len(self.driver.service_calls)
        with self.assertRaises(coffee_control.ControlError) as raised:
            self.command("browser-a", "pump", {"action": "set",
                         "signal": "brew_path_pump", "value": "on"})
        self.assertEqual(raised.exception.code, "override_conflict")
        self.assertEqual(len(self.driver.service_calls), before + 1)
        self.assertEqual(set(self.driver.claims), {library_claim.owner_id})

    def test_native_mask_composition_preserves_independent_library_claim(self):
        library_claim = self.control.claim("library-pid", ("brew_path_pump",),
                                           lease_ms=10000)
        self.command("browser-a", "valve", {"action": "set",
                     "signal": "brew_path_valve", "value": "on"})
        direct_owner = self.control.manual_control._manual_clients["browser-a"]["claims"][
            "brew_path_valve"].owner_id
        self.assertIn(library_claim.owner_id, self.driver.claims)
        self.assertIn(direct_owner, self.driver.claims)
        self.command("browser-a", "release", {"action": "release"})
        self.assertIn(library_claim.owner_id, self.driver.claims)
        self.assertNotIn(direct_owner, self.driver.claims)

    def test_heat_program_uses_twenty_frame_duty_cycle_and_constant_endpoints(self):
        self.command("browser-a", "heat-45", {"action": "set",
                     "signal": "heater_request", "value": 45})
        payload = self.driver.programs[-1]
        self.assertEqual(payload[14], 1)  # repeat
        self.assertEqual(payload[15], 2)
        descriptor_end = 16 + 10 + payload[16]
        durations = [int.from_bytes(payload[descriptor_end:descriptor_end + 4],
                                    "little"),
                     int.from_bytes(payload[descriptor_end + 9:descriptor_end + 13],
                                    "little")]
        self.assertEqual(durations, [9, 11])
        self.command("browser-a", "heat-zero", {"action": "set",
                     "signal": "heater_request", "value": 0})
        payload = self.driver.programs[-1]
        self.assertEqual(payload[14], 2)  # hold, no repeat
        self.assertEqual(payload[15], 1)


if __name__ == "__main__":
    unittest.main()
