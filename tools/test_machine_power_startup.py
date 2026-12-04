import ast
import asyncio
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]


class PowerStartupCompositionTests(unittest.TestCase):
    def test_production_startup_global_start_and_http_composition(self):
        source_path = ROOT / "firmware" / "main.py"
        tree = ast.parse(source_path.read_text(encoding="utf-8"),
                         filename=str(source_path))
        wanted = {"_initialize_machine_power_service",
                  "_start_machine_power_service", "_serve_controller"}
        functions = [node for node in tree.body
                     if isinstance(node, (ast.FunctionDef,
                                          ast.AsyncFunctionDef)) and
                     node.name in wanted]
        self.assertEqual({node.name for node in functions}, wanted)
        calls = []

        class Native:
            def stop_input_snapshot(self):
                return {"ready": True, "read_us": 1234}

        class Control:
            def manual_snapshot(self):
                return {"available": True, "signals": {},
                        "heat": {"mode": "auto", "remaining_ms": 0}}

        control = Control()
        scale = object()
        display = object()
        preferences = object()

        class Power:
            def __init__(self, runtime_id, machine_snapshot, manual_snapshot):
                self.runtime_id = runtime_id
                self.machine_snapshot = machine_snapshot
                self.manual_snapshot = manual_snapshot
                self.started = 0
            def start(self):
                self.started += 1
                return True

        async def serve(*args, **kwargs):
            events.append("serve")
            calls.append((args, kwargs))

        events = []

        def bind_service_providers():
            events.append("bind")

        namespace = {
            "MachinePowerService": Power,
            "_RUNTIME_ID": "runtime-power",
            "_TRANSPORT": Native(),
            "_CONTROL": control,
            "_SCALE": scale,
            "_DISPLAY_UI": display,
            "_PREFERENCES": preferences,
            "_bind_service_providers": bind_service_providers,
            "_POWER": None,
            "_BREW_TEMP": "brew",
            "_TASK_VIEW": "task",
            "_WAKE": "wake",
            "_WORKSPACE": "workspace",
            "_state_snapshot": "state",
            "_live_state_snapshot": "live-state",
            "serve": serve,
        }
        module = ast.Module(body=functions, type_ignores=[])
        exec(compile(module, str(source_path), "exec"), namespace)

        service = namespace["_initialize_machine_power_service"]()
        self.assertIs(namespace["_POWER"], service)
        self.assertEqual(service.runtime_id, "runtime-power")
        self.assertEqual(service.machine_snapshot(),
                         {"ready": True, "read_us": 1234})
        self.assertTrue(service.manual_snapshot()["available"])
        self.assertTrue(namespace["_start_machine_power_service"]())
        self.assertEqual(service.started, 1)
        asyncio.run(namespace["_serve_controller"]("token"))
        self.assertEqual(events, ["bind", "serve"])
        self.assertIs(calls[0][1]["machine_power_service"], service)
        self.assertIs(calls[0][1]["control_service"], control)
        self.assertIs(calls[0][1]["scale_service"], scale)
        self.assertIs(calls[0][1]["preferences_service"], preferences)
        self.assertNotIn("display_ui", calls[0][1])
        self.assertEqual(calls[0][1]["host"], "0.0.0.0")


if __name__ == "__main__":
    unittest.main()
