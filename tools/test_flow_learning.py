import math
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import unittest

from firmware import flow_learning as flow
from firmware.coffee_control import TARGET_FLOW_DEFAULT_SETTINGS


def summary(n=1.9, k=0.19, point=0, count=40, delay=1500, dynamic=True):
    def inputs(t):
        if not dynamic:
            return (-0.3 - 0.2 * point, -3.0 - point)
        return (-0.6 + 0.3 * math.sin(t * 0.7 + point),
                -5 + 2 * math.sin(t * 1.1 + point))
    factors = []
    # Independent modified Gram-Schmidt reference from the full sample matrix.
    for index in range(21):
        rows = []
        for step in range(count):
            t = 12 + step * 0.5
            x, z = inputs(t - delay / 1000)
            y = n * x + k * z
            x, z = inputs(t - index * 0.25)
            rows.append((x, z, y))
        x, z, y = [list(values) for values in zip(*rows)]
        a = math.sqrt(sum(v*v for v in x))
        q = [v/a for v in x]
        b, response_n = sum(u*v for u,v in zip(q,z)), sum(u*v for u,v in zip(q,y))
        rz = [v-u*b for u,v in zip(q,z)]
        ry = [v-u*response_n for u,v in zip(q,y)]
        c = math.sqrt(sum(v*v for v in rz))
        if c < 1e-12:
            c, response_k = 0.0, 0.0
        else:
            q = [v/c for v in rz]
            response_k = sum(u*v for u,v in zip(q,ry))
            ry = [v-u*response_k for u,v in zip(q,ry)]
        residual = math.sqrt(sum(v*v for v in ry))
        factors.extend((a,b,response_n,c,response_k,residual))
    return struct.pack(flow.SUMMARY_FORMAT, count, *factors)


class RollingFlowLearningTests(unittest.TestCase):
    def setUp(self):
        self.settings = dict(TARGET_FLOW_DEFAULT_SETTINGS)
        self.settings.update(drive_exponent=1.2, pressure_coefficient_per_bar=0.4)

    def test_joint_delay_and_coefficients_across_shots_and_order(self):
        archive = flow.empty(self.settings)
        records = [(str(i), summary(point=i)) for i in range(4)]
        for shot_id, blob in records:
            archive, learned = flow.append(archive, self.settings, shot_id, blob)
        self.assertEqual(learned["delay_ms"], 1500)
        self.assertAlmostEqual(learned["mean_drive_exponent"], 1.9, delta=0.01)
        self.assertAlmostEqual(learned["mean_pressure_coefficient_per_bar"], 0.19,
                               delta=0.002)
        shuffled = list(records)
        random.Random(2).shuffle(shuffled)
        other = flow.empty(self.settings)
        for shot_id, blob in shuffled:
            other, _ = flow.append(other, self.settings, shot_id, blob)
        for name in ("mean_drive_exponent", "mean_pressure_coefficient_per_bar",
                     "covariance_nn", "covariance_nk", "covariance_kk"):
            self.assertAlmostEqual(flow.fit(other, self.settings)[name],
                                   learned[name], places=9)

    def test_window_eviction_and_duplicate_dont_count_again(self):
        self.settings["learning_window_shots"] = 2
        archive = flow.empty(self.settings)
        for i in range(35):
            archive, learned = flow.append(archive, self.settings, str(i),
                                           summary(point=i, count=10))
        self.assertEqual(len(archive["shots"]), 10)
        self.assertEqual(learned["independent_observations"], 20)
        self.assertEqual(learned["completed_shots"], 2)
        before = flow.encode(archive)
        duplicate, result = flow.append(archive, self.settings, "34", summary())
        self.assertIsNone(result)
        self.assertEqual(flow.encode(duplicate), before)
        direct = dict(archive, shots=archive["shots"][-2:])
        self.assertEqual(flow.fit(direct, self.settings), learned)
        self.settings["learning_window_shots"] = 10
        self.assertEqual(flow.fit(archive, self.settings)["independent_observations"], 100)

    def test_weak_identification_and_accumulated_certainty(self):
        archive = flow.empty(self.settings)
        archive, one = flow.append(archive, self.settings, "one",
                                   summary(dynamic=False, count=20))
        self.assertGreater(one["covariance_nn"], 1)
        archive, two = flow.append(archive, self.settings, "two",
                                   summary(point=3, dynamic=False, count=20))
        self.assertLess(two["covariance_nn"], one["covariance_nn"] / 10)
        # Additional agreeing evidence makes the same error move parameters less.
        low = flow.empty(self.settings)
        low, _ = flow.append(low, self.settings, "a", summary())
        high = low
        for i in range(6):
            high, _ = flow.append(high, self.settings, str(i), summary())
        def change(a):
            before = flow.fit(a, self.settings)
            _, after = flow.append(a, self.settings, "drift", summary(n=2.1))
            return abs(after["mean_drive_exponent"] - before["mean_drive_exponent"])
        self.assertLess(change(high), change(low))

    def test_archive_restart_validation_and_empty_shot(self):
        archive, learned = flow.append(flow.empty(self.settings), self.settings,
                                       "one", summary())
        blob = flow.encode(archive)
        restored = flow.decode(blob, self.settings)
        self.assertEqual(flow.fit(restored, self.settings)["delay_ms"], learned["delay_ms"])
        self.assertEqual(flow.encode(restored), blob)
        for bad in (blob[:-1], b"BAD!" + blob[4:], blob + b"x"):
            with self.assertRaises(ValueError):
                flow.decode(bad, self.settings)
        changed = dict(self.settings, flow_curve_cg_s=[100] * 10)
        with self.assertRaises(ValueError):
            flow.decode(blob, changed)
        invalid = bytearray(summary())
        invalid[4:8] = struct.pack("<f", float("nan"))
        with self.assertRaises(ValueError):
            flow.append(archive, self.settings, "bad", invalid)
        same, learned = flow.append(archive, self.settings, "empty", bytes(508))
        self.assertIsNone(learned)
        self.assertIs(same, archive)

    @unittest.skipUnless(os.environ.get("COFFEE_MICROPYTHON_DIR"),
                         "set COFFEE_MICROPYTHON_DIR to test target float precision")
    def test_pinned_micropython_single_precision_fit_and_archive(self):
        micropython = Path(os.environ["COFFEE_MICROPYTHON_DIR"])
        with tempfile.TemporaryDirectory(prefix="coffee-flow-float-") as temporary:
            root = Path(temporary)
            build = root / "build"
            module = root / "modules" / "diagnostics"
            module.mkdir(parents=True)
            # Coffee patches compile diagnostics into the pinned ESP runtime;
            # the Unix arithmetic witness has no hardware diagnostics owner.
            (module / "host_diagnostics.c").write_text(
                '#include <stdbool.h>\n'
                'bool coffee_startup_diagnostics_compile_enter(const char *p) '
                '{ (void)p; return false; }\n'
                'void coffee_startup_diagnostics_compile_return(const char *p) '
                '{ (void)p; }\n')
            (module / "micropython.mk").write_text(
                'SRC_USERMOD_LIB_C += $(USERMOD_DIR)/host_diagnostics.c\n')
            command = ["make", "-C", str(micropython / "ports/unix"), "-j4",
                "BUILD=" + str(build), "VARIANT=standard", "FROZEN_MANIFEST=",
                "USER_C_MODULES=" + str(root / "modules"),
                "MICROPY_PY_BTREE=0", "MICROPY_PY_FFI=0", "MICROPY_PY_SSL=0",
                "CFLAGS_EXTRA=-DMICROPY_FLOAT_IMPL=MICROPY_FLOAT_IMPL_FLOAT"]
            result = subprocess.run(command, capture_output=True, text=True, timeout=300)
            self.assertEqual(result.returncode, 0, result.stdout[-3000:] + result.stderr[-3000:])
            cases = []
            for dynamic in (False, True):
                settings = dict(self.settings, log_flow_observation_noise_sd=0.005)
                archive = flow.empty(settings)
                records = []
                for i in range(10):
                    blob = summary(point=i if dynamic else 0, dynamic=dynamic)
                    records.append(blob.hex())
                    archive, expected = flow.append(archive, settings, str(i), blob)
                cases.append({"settings": settings, "records": records, "expected": expected})
            fixture = root / "cases.json"
            fixture.write_text(json.dumps(cases))
            guest = root / "check.py"
            module_dir = Path(__file__).resolve().parents[1] / "firmware"
            guest.write_text("import sys, json, binascii\nsys.path.insert(0, %r)\n" % str(module_dir) +
                "import flow_learning as flow\n" +
                "for case in json.load(open(%r)):\n" % str(fixture) +
                "    settings = case['settings']\n"
                "    archive = flow.empty(settings)\n"
                "    for i, record in enumerate(case['records']):\n"
                "        archive, actual = flow.append(archive, settings, str(i), binascii.unhexlify(record))\n"
                "    for name in ('mean_drive_exponent', 'mean_pressure_coefficient_per_bar', 'covariance_nn', 'covariance_nk', 'covariance_kk'):\n"
                "        assert abs(actual[name] - case['expected'][name]) < 0.001, (name, actual[name], case['expected'][name])\n"
                "    assert actual['delay_ms'] == case['expected']['delay_ms']\n"
                "    blob = flow.encode(archive)\n"
                "    assert flow.encode(flow.decode(blob, settings)) == blob\n"
                "print('PASS target single-precision fit and archive')\n")
            result = subprocess.run([str(build / "micropython"), str(guest)],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
