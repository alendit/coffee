import unittest

from firmware.machine_data import MachineDataService


class ExtractionWindowTests(unittest.TestCase):
    def test_cleaning_discards_provisional_shot_window_without_completing_it(self):
        service = MachineDataService.__new__(MachineDataService)
        service._extraction_state = (0, None, ())

        provisional = service._extraction_windows({
            "monotonic_us": 1000000,
            "sample_age_ms": 0,
            "timer_state": "shot",
            "timer_text": "00:00",
        })
        self.assertEqual(provisional, [{
            "start_monotonic_us": 1000000,
            "end_monotonic_us": None,
            "complete": False,
        }])

        cleaning = service._extraction_windows({
            "monotonic_us": 1200000,
            "sample_age_ms": 0,
            "timer_state": "cleaning",
            "timer_text": "CLEANING",
        })
        self.assertEqual(cleaning, [])

        ready = service._extraction_windows({
            "monotonic_us": 1500000,
            "sample_age_ms": 0,
            "timer_state": "ready",
            "timer_text": "READY",
        })
        self.assertEqual(ready, [])

        next_shot = service._extraction_windows({
            "monotonic_us": 2000000,
            "sample_age_ms": 0,
            "timer_state": "shot",
            "timer_text": "00:00",
        })
        self.assertEqual(next_shot, [{
            "start_monotonic_us": 2000000,
            "end_monotonic_us": None,
            "complete": False,
        }])


if __name__ == "__main__":
    unittest.main()
