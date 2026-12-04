"""Focused witnesses for the offline pump response seed fit."""

import math
import unittest

from tools.seed_pump_flow_model import (
    fit_two_parameter,
    invalid_interval_intersects,
    pressure_window_is_admissible,
    pressure_loss_intervals,
    response_window_is_admissible,
)


class SeedPumpFlowModelTests(unittest.TestCase):
    def test_two_feature_log_fit_recovers_known_response(self):
        exponent = 1.72
        pressure_coefficient = 0.18
        q_max = 10.53
        observations = []
        for free_flow in (1.1, 2.4, 4.0, 6.5, 9.2):
            for pressure in (0.7, 1.4, 2.6, 4.1):
                observed = q_max * (free_flow / q_max) ** exponent * \
                    math.exp(-pressure_coefficient * pressure)
                observations.append({"free_flow_g_s": free_flow,
                    "pressure_bar": pressure,
                    "observed_flow_g_s": observed})
        fit = fit_two_parameter(observations, q_max)
        self.assertIsNotNone(fit)
        self.assertAlmostEqual(fit["drive_exponent"], exponent, places=10)
        self.assertAlmostEqual(fit["pressure_coefficient_per_bar"],
                               pressure_coefficient, places=10)

    def test_window_rejects_opv_pulse_between_feature_samples(self):
        times = [0, 100_000, 150_000, 200_000, 300_000]
        pressure = [8_000, 8_100, 10_800, 8_200, 8_300]
        self.assertFalse(pressure_window_is_admissible(
            times, pressure, 100_000, 250_000, 10_693))

    def test_window_rejects_pressure_crossing_at_start_bracket(self):
        times = [0, 50, 100, 150, 200, 250]
        pressure = [10_500, 10_800, 10_600, 10_500, 10_400, 10_300]
        self.assertFalse(pressure_window_is_admissible(
            times, pressure, 75, 200, 10_693))

    def test_window_rejects_pressure_crossing_at_scale_endpoint_bracket(self):
        times = [0, 50, 100, 150, 200, 250]
        pressure = [10_200, 10_300, 10_400, 10_500, 10_600, 10_800]
        self.assertFalse(pressure_window_is_admissible(
            times, pressure, 75, 225, 10_693))

    def test_window_rejects_unobserved_internal_pressure_gap(self):
        times = [0, 100_000, 3_000_000, 3_100_000, 3_200_000]
        pressure = [8_000, 8_000, 8_000, 8_000, 8_000]
        self.assertFalse(pressure_window_is_admissible(
            times, pressure, 50_000, 3_150_000, 10_693))

    def test_window_allows_brackets_at_one_second_limit(self):
        times = [0, 1_000_000, 2_000_000]
        pressure = [8_000, 8_000, 8_000]
        self.assertTrue(pressure_window_is_admissible(
            times, pressure, 500_000, 1_500_000, 10_693))

    def test_pressure_quality_loss_span_and_point_markers_are_inclusive(self):
        intervals = pressure_loss_intervals([
            {"loss_first_received_us": 100, "loss_last_received_us": 200},
            {"received_us": 300, "loss_first_received_us": None,
             "loss_last_received_us": None},
        ])
        self.assertEqual(intervals, [(100, 200), (300, 300)])
        self.assertTrue(invalid_interval_intersects(intervals, 200, 250))
        self.assertTrue(invalid_interval_intersects(intervals, 300, 400))
        self.assertFalse(invalid_interval_intersects(intervals, 201, 299))

    def test_response_window_rejects_pressure_quality_marker(self):
        times = [0, 100_000, 200_000, 300_000]
        pressure = [8_000] * len(times)
        self.assertTrue(pressure_window_is_admissible(
            times, pressure, 50_000, 250_000, 10_693))
        self.assertFalse(response_window_is_admissible(
            times, pressure, 50_000, 250_000, 10_693, [(150_000, 150_000)]))
        self.assertTrue(response_window_is_admissible(
            times, pressure, 50_000, 250_000, 10_693, [(300_001, 400_000)]))


if __name__ == "__main__":
    unittest.main()
